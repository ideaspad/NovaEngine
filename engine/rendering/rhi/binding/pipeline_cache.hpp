#pragma once

#include "binding/pipeline.hpp"
#include "device/device.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"

namespace nova::rhi {

// RHI-level immutable pipeline cache keyed by canonical descriptor content
// (labels excluded). Same description reuses the compiled handle; device epoch
// changes invalidate entries so stale handles are never returned.
class PipelineCache {
public:
    PipelineCache() noexcept = default;
    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, IDevice& device,
                                          size_t maxEntries = 0) noexcept;
    [[nodiscard]] Result<RenderPipelineHandle> GetOrCreate(const RenderPipelineDesc& desc,
                                                           PipelineKey128* outKey = nullptr) noexcept;
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Non-shipping test hook: forces a caller-supplied 128-bit key to exercise
    // full canonical descriptor equality on hash collisions.
    [[nodiscard]] Result<RenderPipelineHandle> GetOrCreateWithForcedKeyForTest(
            const RenderPipelineDesc& desc, PipelineKey128 forcedKey) noexcept;
#endif
    void Clear() noexcept;
    void DestroyAllPipelines() noexcept;

    [[nodiscard]] size_t Size() const noexcept { return m_entries.Size(); }
    [[nodiscard]] size_t MaxEntries() const noexcept { return m_maxEntries; }
    [[nodiscard]] u64 Hits() const noexcept { return m_hits; }
    [[nodiscard]] u64 Misses() const noexcept { return m_misses; }
    [[nodiscard]] u64 HashCollisions() const noexcept { return m_hashCollisions; }
    [[nodiscard]] u64 StaleEvictions() const noexcept { return m_staleEvictions; }
    [[nodiscard]] u64 EpochInvalidations() const noexcept { return m_epochInvalidations; }
    [[nodiscard]] u32 DeviceEpoch() const noexcept { return m_epoch; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
    [[nodiscard]] static PipelineKey128 ComputeKey(const RenderPipelineDesc& desc) noexcept;

private:
    struct Entry {
        PipelineKey128 key{};
        RenderPipelineHandle handle{};
    };

    [[nodiscard]] Result<RenderPipelineHandle> GetOrCreateInternal(const RenderPipelineDesc& desc,
                                                                   const PipelineKey128* forcedKey,
                                                                   PipelineKey128* outKey) noexcept;
    [[nodiscard]] bool IsEntryLive(const Entry& entry, u32 currentEpoch,
                                   const RenderPipelineInfo** outInfo) const noexcept;
    size_t PruneStaleEntries(u32 currentEpoch) noexcept;
    [[nodiscard]] bool EnsureCapacityForInsert() noexcept;

    IDevice* m_device = nullptr;
    u32 m_epoch = 0;
    AllocatorContext m_allocator{};
    Array<Entry> m_entries;
    size_t m_maxEntries = 0;
    u64 m_hits = 0;
    u64 m_misses = 0;
    u64 m_hashCollisions = 0;
    u64 m_staleEvictions = 0;
    u64 m_epochInvalidations = 0;
};

} // namespace nova::rhi
