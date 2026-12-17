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

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, IDevice& device) noexcept;
    [[nodiscard]] Result<RenderPipelineHandle> GetOrCreate(const RenderPipelineDesc& desc,
                                                           PipelineKey128* outKey = nullptr) noexcept;
    void Clear() noexcept;

    [[nodiscard]] size_t Size() const noexcept { return m_entries.Size(); }
    [[nodiscard]] u64 Hits() const noexcept { return m_hits; }
    [[nodiscard]] u64 Misses() const noexcept { return m_misses; }
    [[nodiscard]] u32 DeviceEpoch() const noexcept { return m_epoch; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
    [[nodiscard]] static PipelineKey128 ComputeKey(const RenderPipelineDesc& desc) noexcept;

private:
    struct Entry {
        PipelineKey128 key{};
        RenderPipelineHandle handle{};
    };

    IDevice* m_device = nullptr;
    u32 m_epoch = 0;
    AllocatorContext m_allocator{};
    Array<Entry> m_entries;
    u64 m_hits = 0;
    u64 m_misses = 0;
};

} // namespace nova::rhi
