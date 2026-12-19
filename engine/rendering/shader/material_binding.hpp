#pragma once

#include <stddef.h>
#include <stdint.h>

#include "binding/pipeline.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "shader/shader_digest.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

// Unified 6 blend presets for WP-07 / RFC-0013 §06 / docs/rhi.md §5.3 / presentation material.md §5.
enum class BlendPreset : uint8_t {
    Opaque = 0,
    Alpha = 1,
    Premul = 2,
    Additive = 3,
    Multiply = 4,
    Screen = 5,
};

struct BlendPresetSpec {
    BlendPreset preset = BlendPreset::Opaque;
    const char* name = "Opaque";
    rhi::BlendState blend{};
    bool premultipliedInput = false;
    bool linearColorSpace = false;
};

[[nodiscard]] const BlendPresetSpec& GetBlendPresetSpec(BlendPreset preset) noexcept;
[[nodiscard]] const char* BlendPresetName(BlendPreset preset) noexcept;
[[nodiscard]] rhi::ColorTargetState MakeColorTargetState(rhi::Format format,
                                                         BlendPreset preset,
                                                         uint8_t writeMask = 0x0Fu) noexcept;

// Lease token binding shader packages, material snapshots, and cached PSOs to a live mount generation.
struct PackageLeaseToken {
    uint32_t id = 0;
    uint32_t generation = 0;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return id != 0u && generation != 0u; }
    [[nodiscard]] constexpr bool operator==(const PackageLeaseToken& other) const noexcept {
        return id == other.id && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const PackageLeaseToken& other) const noexcept {
        return !(*this == other);
    }
};

// Tracks live shader package leases; releasing a lease or advancing device epoch immediately expires it.
class LeaseRegistry {
public:
    LeaseRegistry() noexcept = default;
    ~LeaseRegistry() noexcept { Reset(); }

    LeaseRegistry(const LeaseRegistry&) = delete;
    LeaseRegistry& operator=(const LeaseRegistry&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<PackageLeaseToken> AcquireLease(uint32_t deviceEpoch,
                                                         const Digest32& packageDigest) noexcept;
    [[nodiscard]] Result<void> ReleaseLease(PackageLeaseToken token) noexcept;
    void InvalidateOlderEpochs(uint32_t currentDeviceEpoch) noexcept;

    [[nodiscard]] bool IsLive(PackageLeaseToken token, uint32_t currentDeviceEpoch) const noexcept;
    [[nodiscard]] bool IsLiveForPackage(PackageLeaseToken token, uint32_t currentDeviceEpoch,
                                        const Digest32& packageDigest) const noexcept;
    [[nodiscard]] size_t ActiveLeaseCount() const noexcept { return m_activeCount; }

private:
    struct LeaseSlot {
        uint32_t id = 0;
        uint32_t generation = 0;
        uint32_t deviceEpoch = 0;
        Digest32 packageDigest{};
        bool active = false;
    };

    AllocatorContext m_allocator{};
    Array<LeaseSlot> m_slots;
    uint32_t m_nextId = 1u;
    uint32_t m_nextGeneration = 1u;
    size_t m_activeCount = 0;
    bool m_initialized = false;
};

struct BoundTextureSlot {
    uint32_t group = 0;
    uint32_t binding = 0;
    rhi::TextureViewHandle view{};
    uint64_t sourceVersion = 0;
};

struct BoundSamplerSlot {
    uint32_t group = 0;
    uint32_t binding = 0;
    rhi::SamplerHandle sampler{};
};

// Frozen material channel inputs (excludes per-object transforms/colors and dynamic batch texture slots).
struct MaterialBindingSnapshotDesc {
    uint32_t deviceEpoch = 0;
    PackageLeaseToken lease{};
    StringView materialId{};
    StringView passId{};
    rhi::PipelineLayoutHandle pipelineLayout{};
    Span<const uint8_t> constantBytes{};
    Span<const BoundTextureSlot> textures{};
    Span<const BoundSamplerSlot> samplers{};
};

struct MaterialBindingSnapshot {
    uint64_t materialBindingId = 0;
    Digest32 contentDigest{};
    uint32_t deviceEpoch = 0;
    PackageLeaseToken lease{};
    String materialId;
    String passId;
    rhi::PipelineLayoutHandle pipelineLayout{};
    Array<uint8_t> constantBytes;
    Array<BoundTextureSlot> textures;
    Array<BoundSamplerSlot> samplers;
    uint32_t refCount = 0;
};

struct MaterialBindingCacheStats {
    uint64_t dedupHits = 0;
    uint64_t misses = 0;
    uint64_t digestCollisions = 0;
    uint64_t leaseRejections = 0;
    uint64_t epochRejections = 0;
    uint64_t activeSnapshots = 0;
};

// Immutable binding snapshot registry keyed by full frozen content (never hash-only).
// Identical active values share materialBindingId; expired leases and stale device epochs are rejected.
class MaterialBindingCache {
public:
    MaterialBindingCache() noexcept = default;
    ~MaterialBindingCache() noexcept { Reset(); }

    MaterialBindingCache(const MaterialBindingCache&) = delete;
    MaterialBindingCache& operator=(const MaterialBindingCache&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<uint64_t> AcquireSnapshot(const MaterialBindingSnapshotDesc& desc,
                                                   uint32_t currentDeviceEpoch,
                                                   const LeaseRegistry* leases = nullptr) noexcept;

    [[nodiscard]] Result<const MaterialBindingSnapshot*> ResolveSnapshot(
            uint64_t materialBindingId,
            uint32_t currentDeviceEpoch,
            const LeaseRegistry* leases = nullptr) noexcept;

    [[nodiscard]] Result<void> ReleaseSnapshot(uint64_t materialBindingId) noexcept;
    size_t PurgeExpired(uint32_t currentDeviceEpoch, const LeaseRegistry* leases = nullptr) noexcept;

    [[nodiscard]] const MaterialBindingCacheStats& Stats() const noexcept { return m_stats; }
    [[nodiscard]] size_t ActiveCount() const noexcept { return m_entries.Size(); }

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
    // Test-only hook to force a specific content digest and verify collision resistance (full content compare).
    [[nodiscard]] Result<uint64_t> AcquireSnapshotWithDigestForTest(const MaterialBindingSnapshotDesc& desc,
                                                                    uint32_t currentDeviceEpoch,
                                                                    const Digest32& forcedDigest,
                                                                    const LeaseRegistry* leases = nullptr) noexcept;
#endif

private:
    [[nodiscard]] Result<uint64_t> AcquireInternal(const MaterialBindingSnapshotDesc& desc,
                                                   uint32_t currentDeviceEpoch,
                                                   const Digest32* forcedDigest,
                                                   const LeaseRegistry* leases) noexcept;

    AllocatorContext m_allocator{};
    Array<MaterialBindingSnapshot> m_entries;
    uint64_t m_nextBindingId = 1u;
    MaterialBindingCacheStats m_stats{};
    bool m_initialized = false;
};

} // namespace nova::shader
