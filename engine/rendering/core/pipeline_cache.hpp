#pragma once

#include "binding/pipeline.hpp"
#include "device/device.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"

namespace nova::render {

enum class ShaderDomain : rhi::u8 {
    Canvas2D = 0,
    // Value 1 is retired. Keep existing cache domains stable.
    PostProcess = 2,
    ParticleSimulation,
};

[[nodiscard]] constexpr bool IsValidShaderDomain(ShaderDomain domain) noexcept {
    return domain == ShaderDomain::Canvas2D || domain == ShaderDomain::PostProcess ||
           domain == ShaderDomain::ParticleSimulation;
}

[[nodiscard]] inline const char* ShaderDomainName(ShaderDomain domain) noexcept {
    switch (domain) {
        case ShaderDomain::Canvas2D: return "Canvas2D";
        case ShaderDomain::PostProcess: return "PostProcess";
        case ShaderDomain::ParticleSimulation: return "ParticleSimulation";
    }
    return "Unknown";
}

// Immutable PSO cache keyed by domain + normalized pipeline description.
// Same description reuses the compiled handle; device epoch changes invalidate
// the entire cache so stale handles are never returned after device rebuild.
class PipelineCache {
public:
    PipelineCache() noexcept = default;
    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::IDevice& device) noexcept;
    [[nodiscard]] Result<rhi::RenderPipelineHandle> GetOrCreate(ShaderDomain domain,
                                                                const rhi::RenderPipelineDesc& desc) noexcept;
    void Clear() noexcept;

    [[nodiscard]] size_t Size() const noexcept { return m_entries.Size(); }
    [[nodiscard]] rhi::u64 Hits() const noexcept { return m_hits; }
    [[nodiscard]] rhi::u64 Misses() const noexcept { return m_misses; }
    [[nodiscard]] rhi::u32 DeviceEpoch() const noexcept { return m_epoch; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
    [[nodiscard]] static rhi::PipelineKey128 ComputeKey(ShaderDomain domain,
                                                        const rhi::RenderPipelineDesc& desc) noexcept;

private:
    struct Entry {
        rhi::PipelineKey128 key{};
        ShaderDomain domain = ShaderDomain::Canvas2D;
        rhi::RenderPipelineHandle handle{};
    };

    rhi::IDevice* m_device = nullptr;
    rhi::u32 m_epoch = 0;
    AllocatorContext m_allocator{};
    Array<Entry> m_entries;
    rhi::u64 m_hits = 0;
    rhi::u64 m_misses = 0;
};

} // namespace nova::render
