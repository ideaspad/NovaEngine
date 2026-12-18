#pragma once

#include "batcher2d.hpp"

namespace nova::render {

struct BatchFrameStats2D {
    size_t cacheLimit = 0;
    size_t cachedGroups = 0;
    uint64_t residentBytes = 0; // CPU table capacities, excluding RHI-owned objects.
    uint64_t hits = 0;
    uint64_t creates = 0;
    uint64_t evictions = 0;
    uint64_t busyFrames = 0;
};

// One render thread, one device. This object owns its cached groups exclusively.
// The caller owns views, buffers, layouts and samplers, and must keep the device
// alive through Shutdown. Invalidate before retiring those resources.
class BatchFrames2D {
public:
    BatchFrames2D() noexcept = default;
    ~BatchFrames2D();
    BatchFrames2D(const BatchFrames2D&) = delete;
    BatchFrames2D& operator=(const BatchFrames2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::IDevice& device,
                                          size_t cacheLimit = 128u) noexcept;
    [[nodiscard]] Result<void> Shutdown() noexcept;

    // Capacities cover all passes. Use the returned index for the corresponding
    // external GPU buffer set, including its viewport constants.
    [[nodiscard]] Result<uint32_t> BeginFrame(size_t batchCapacity, size_t viewCapacity) noexcept;
    [[nodiscard]] Result<void> RegisterView(rhi::TextureHandle texture, rhi::TextureViewHandle view,
                                            uint64_t generation) noexcept;
    [[nodiscard]] Result<rhi::TextureViewHandle> FindView(rhi::TextureHandle texture) const noexcept;
    // Resolve every sampled view (including placeholders) against RegisterView.
    // The returned group remains pinned until EndFrame. Do not save it across frames.
    [[nodiscard]] Result<rhi::BindGroupHandle> ResolveGroup(const rhi::BindGroupDesc& desc) noexcept;
    [[nodiscard]] Result<void> AddBatch(Span<const rhi::BindGroupHandle> groups, uint32_t textureGroup = 0u) noexcept;
    [[nodiscard]] Span<const BatchBindings2D> Bindings() const noexcept;
    // Ends all borrows. Pass the last successful prefix token even on partial
    // failure. Pass {} only when no queue submission used the slot.
    [[nodiscard]] Result<void> EndFrame(rhi::SubmissionToken lastToken) noexcept;

    [[nodiscard]] Result<void> InvalidateView(rhi::TextureViewHandle view) noexcept;
    // Safe mid-frame eviction path for unpinned views (used by TextureViewCache2D LRU eviction).
    // Rejects with InvalidState if the view is registered in the active frame or pinned in any live bind group.
    [[nodiscard]] Result<void> EvictUnpinnedView(rhi::TextureViewHandle view) noexcept;
    [[nodiscard]] Result<void> InvalidateAll() noexcept;
    [[nodiscard]] BatchFrameStats2D Stats() const noexcept;

private:
    struct View {
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle handle{};
        uint64_t generation = 0;
    };
    struct Slot {
        Array<View> views;
        Array<rhi::BindGroupHandle> handles;
        Array<BatchBindings2D> bindings;
        rhi::SubmissionToken token{};
    };
    struct CachedGroup {
        rhi::BindGroupHandle group{};
        rhi::BindGroupLayoutHandle layout{};
        FixedArray<rhi::BindGroupEntry, rhi::kDefaultMaxBindingsPerBindGroup> entries{};
        FixedArray<uint64_t, rhi::kDefaultMaxBindingsPerBindGroup> generations{};
        size_t count = 0;
        uint64_t lastUsedTick = 0;
        bool pinned = false;

        [[nodiscard]] bool Matches(const CachedGroup& other) const noexcept;
        [[nodiscard]] bool Uses(rhi::TextureViewHandle view, const uint64_t* replacement) const noexcept;
    };

    [[nodiscard]] bool Live() const noexcept;
    [[nodiscard]] Result<void> Evict(size_t index) noexcept;
    [[nodiscard]] Result<void> RemoveView(rhi::TextureViewHandle view, const uint64_t* replacement) noexcept;

    rhi::IDevice* m_device = nullptr;
    uint32_t m_epoch = 0;
    uint64_t m_lastRetirement = 0;
    uint64_t m_lruTick = 0;
    FixedArray<Slot, rhi::kMaxFramesInFlight> m_slots{};
    uint32_t m_cursor = 0;
    Slot* m_current = nullptr;
    Array<CachedGroup> m_cache;
    BatchFrameStats2D m_stats{};
};

// Creates all 5 canonical BlendMode2D pipelines (Opaque/Alpha/Premul/Additive/Multiply)
// from a base RenderPipelineDesc (overriding color target blend state per mode).
// Cleans up partially created pipelines on failure so zero GPU leaks occur.
[[nodiscard]] Result<void> CreateBlendPipelines2D(rhi::IDevice& device, const rhi::RenderPipelineDesc& baseDesc,
                                                  rhi::Format colorFormat, BlendPipelineSet2D& out) noexcept;
[[nodiscard]] Result<void> DestroyBlendPipelines2D(rhi::IDevice& device, BlendPipelineSet2D& set) noexcept;

} // namespace nova::render
