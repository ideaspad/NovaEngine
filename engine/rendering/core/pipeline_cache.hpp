#pragma once

#include <type_traits>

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

// Optional package/asset lease tag bound to cached PSO entries.
struct PipelineLeaseTag {
    rhi::u32 id = 0;
    rhi::u32 generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return id != 0u && generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const PipelineLeaseTag& other) const noexcept {
        return id == other.id && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const PipelineLeaseTag& other) const noexcept {
        return !(*this == other);
    }
};

struct PipelineLeaseValidator {
    void* context = nullptr;
    bool (*isLive)(void* context, PipelineLeaseTag lease, rhi::u32 deviceEpoch) noexcept = nullptr;

    [[nodiscard]] bool Check(PipelineLeaseTag lease, rhi::u32 deviceEpoch) const noexcept {
        if (lease == PipelineLeaseTag{}) {
            return true;
        }
        return lease.IsValid() && isLive != nullptr && isLive(context, lease, deviceEpoch);
    }
};

using PipelineNowUsFn = double (*)() noexcept;

enum class PipelineLookupKind : rhi::u8 {
    Runtime = 0,
    Prewarm = 1,
};

struct PipelineAcquireResult {
    rhi::RenderPipelineHandle handle{};
    rhi::PipelineKey128 key{};
    bool fromCache = false;
    double createUs = 0.0;
};

struct PipelineCacheStats {
    rhi::u64 hits = 0;
    rhi::u64 misses = 0;
    rhi::u64 hashCollisions = 0;
    rhi::u64 staleEvictions = 0;
    rhi::u64 leaseRejections = 0;
    rhi::u64 epochInvalidations = 0;
    rhi::u64 distinctPrograms = 0;
    rhi::u64 firstBoundCount = 0;
    rhi::u64 firstDrawnCount = 0;
    rhi::u64 prewarmedUnusedCount = 0;
    double totalCreateUs = 0.0;
    double totalFirstDrawUs = 0.0;
};

// Zero-allocation hitch & warm-hit telemetry counters.
// Cleared on Initialize() or explicitly via ResetTelemetry() without evicting cached PSOs.
struct PipelineCacheTelemetry {
    rhi::u64 totalLookups = 0;
    rhi::u64 cacheHits = 0;
    rhi::u64 prewarmHits = 0;
    rhi::u64 prewarmCompiles = 0;
    rhi::u64 coldRuntimeCompiles = 0;
    rhi::u64 deviceGenerationInvalidations = 0;
    rhi::u64 evictions = 0;
    double maxSingleCompileUs = 0.0;
    double maxColdRuntimeCompileUs = 0.0;

    [[nodiscard]] constexpr bool HasRuntimeHitch() const noexcept {
        return coldRuntimeCompiles > 0u;
    }

    [[nodiscard]] constexpr double HitRate() const noexcept {
        return totalLookups == 0u ? 0.0 : static_cast<double>(cacheHits) / static_cast<double>(totalLookups);
    }
};

static_assert(std::is_trivially_copyable_v<PipelineCacheTelemetry>,
              "PipelineCacheTelemetry must stay zero-alloc and trivially copyable");

// Consolidated single-entry full PSO cache keyed by domain + G02 canonical pipeline key.
// NEVER relies on 128-bit hash alone: every hash match verifies full canonical descriptor
// equality (RenderPipelineDescMatchesInfo), device epoch, indirect dependency liveness
// (VS/FS + PipelineLayout + BindGroupLayouts), and optional package lease validity.
class PipelineCache {
public:
    PipelineCache() noexcept = default;
    PipelineCache(const PipelineCache&) = delete;
    PipelineCache& operator=(const PipelineCache&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, rhi::IDevice& device) noexcept;
    void SetLeaseValidator(PipelineLeaseValidator validator) noexcept { m_leaseValidator = validator; }

    [[nodiscard]] Result<rhi::RenderPipelineHandle> GetOrCreate(ShaderDomain domain,
                                                                const rhi::RenderPipelineDesc& desc) noexcept;

    [[nodiscard]] Result<PipelineAcquireResult> GetOrCreateEx(
            ShaderDomain domain,
            const rhi::RenderPipelineDesc& desc,
            PipelineLeaseTag lease = {},
            PipelineNowUsFn nowUs = nullptr,
            PipelineLookupKind lookupKind = PipelineLookupKind::Runtime) noexcept;

    // Prewarm a pipeline ahead of runtime rendering; marks the cached entry as prewarmed
    // so subsequent runtime hits record prewarmHits and avoid coldRuntimeCompiles hitches.
    [[nodiscard]] Result<PipelineAcquireResult> Prewarm(ShaderDomain domain,
                                                        const rhi::RenderPipelineDesc& desc,
                                                        PipelineLeaseTag lease = {},
                                                        PipelineNowUsFn nowUs = nullptr) noexcept;

    // Telemetry for separating prewarmed PSO creation from first bind and actual first draw.
    void RecordPipelineBound(rhi::RenderPipelineHandle handle, rhi::u64 frameIndex) noexcept;
    void RecordPipelineFirstDraw(rhi::RenderPipelineHandle handle, rhi::u64 frameIndex, double drawUs) noexcept;

    // Expire and evict all cached PSOs bound to a revoked package lease.
    size_t InvalidateLease(PipelineLeaseTag lease, bool destroyHandles = false) noexcept;

    // Destroy all currently cached handles on the active device epoch and clear entries.
    void DestroyAllPipelines() noexcept;
    void Clear() noexcept;

    [[nodiscard]] size_t Size() const noexcept { return m_entries.Size(); }
    [[nodiscard]] rhi::u64 Hits() const noexcept { return m_hits; }
    [[nodiscard]] rhi::u64 Misses() const noexcept { return m_misses; }
    [[nodiscard]] rhi::u32 DeviceEpoch() const noexcept { return m_epoch; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_device != nullptr; }
    [[nodiscard]] PipelineCacheStats Stats() const noexcept;
    [[nodiscard]] PipelineCacheTelemetry Telemetry() const noexcept { return m_telemetry; }
    void ResetTelemetry() noexcept { m_telemetry = PipelineCacheTelemetry{}; }

    // Delegates directly to rhi::ComputeCanonicalPipelineKey (single canonical key across RHI + RenderCore).
    [[nodiscard]] static rhi::PipelineKey128 ComputeKey(ShaderDomain domain,
                                                        const rhi::RenderPipelineDesc& desc) noexcept;

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Test-only entry that forces a specific 128-bit key to prove full-descriptor collision safety.
    [[nodiscard]] Result<PipelineAcquireResult> GetOrCreateWithForcedKeyForTest(
            ShaderDomain domain,
            const rhi::RenderPipelineDesc& desc,
            rhi::PipelineKey128 forcedKey,
            PipelineLeaseTag lease = {},
            PipelineNowUsFn nowUs = nullptr,
            PipelineLookupKind lookupKind = PipelineLookupKind::Runtime) noexcept;
#endif

private:
    struct Entry {
        rhi::PipelineKey128 key{};
        ShaderDomain domain = ShaderDomain::Canvas2D;
        PipelineLeaseTag lease{};
        rhi::RenderPipelineHandle handle{};
        rhi::ShaderModuleHandle vertexShader{};
        rhi::ShaderModuleHandle fragmentShader{};
        rhi::Digest256 mappingDigest{};
        bool hasMappingDigest = false;
        bool prewarmed = false;
        bool boundRecorded = false;
        bool firstDrawRecorded = false;
        rhi::u64 firstBoundFrame = 0;
        rhi::u64 firstDrawFrame = 0;
        double createUs = 0.0;
        double firstDrawUs = 0.0;
    };

    [[nodiscard]] Result<PipelineAcquireResult> GetOrCreateInternal(
            ShaderDomain domain,
            const rhi::RenderPipelineDesc& desc,
            const rhi::PipelineKey128* forcedKey,
            PipelineLeaseTag lease,
            PipelineNowUsFn nowUs,
            PipelineLookupKind lookupKind) noexcept;

    [[nodiscard]] bool VerifyDependenciesLive(const rhi::RenderPipelineInfo& info,
                                              rhi::u32 currentEpoch) const noexcept;
    [[nodiscard]] rhi::u64 CountDistinctPrograms() const noexcept;

    rhi::IDevice* m_device = nullptr;
    rhi::u32 m_epoch = 0;
    AllocatorContext m_allocator{};
    Array<Entry> m_entries;
    PipelineLeaseValidator m_leaseValidator{};
    rhi::u64 m_hits = 0;
    rhi::u64 m_misses = 0;
    rhi::u64 m_hashCollisions = 0;
    rhi::u64 m_staleEvictions = 0;
    rhi::u64 m_leaseRejections = 0;
    rhi::u64 m_epochInvalidations = 0;
    rhi::u64 m_firstBoundCount = 0;
    rhi::u64 m_firstDrawnCount = 0;
    double m_totalCreateUs = 0.0;
    double m_totalFirstDrawUs = 0.0;
    PipelineCacheTelemetry m_telemetry{};
};

} // namespace nova::render
