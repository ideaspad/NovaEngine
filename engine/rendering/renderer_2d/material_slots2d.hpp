#pragma once

#include <cstddef>
#include <cstdint>

#include "device/handles.hpp"
#include "draw_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"

namespace nova::render {

inline constexpr uint32_t kMaxCustomMaterialTextures = 4u;
inline constexpr uint32_t kMaxCustomMaterialConstantBytes = 256u;

// Fixed texture/sampler channel bound by a custom 2D fragment material.
// Tracked separately from dynamic Batcher2D sprite texture slots (docs/renderer-2d.md §4).
struct CustomMaterialTextureBinding2D {
    rhi::TextureHandle texture{};
    rhi::TextureViewHandle view{};
    rhi::SamplerHandle sampler{};
    uint64_t resourceGeneration = 0u;
    uint32_t binding = 0u;

    [[nodiscard]] constexpr bool operator==(const CustomMaterialTextureBinding2D& other) const noexcept {
        return texture == other.texture && view == other.view && sampler == other.sampler &&
               resourceGeneration == other.resourceGeneration && binding == other.binding;
    }

    [[nodiscard]] constexpr bool operator!=(const CustomMaterialTextureBinding2D& other) const noexcept {
        return !(*this == other);
    }
};

// Immutable descriptor for registering a custom 2D fragment material slot.
struct CustomMaterialDesc2D {
    uint32_t deviceEpoch = 0u;
    rhi::RenderPipelineHandle pipeline{};
    rhi::BindGroupLayoutHandle layout{};
    rhi::BindGroupHandle bindGroup{};
    uint32_t bindGroupSlot = 1u;
    FixedArray<CustomMaterialTextureBinding2D, kMaxCustomMaterialTextures> fixedTextures{};
    uint32_t fixedTextureCount = 0u;
    Span<const uint8_t> constantBytes{};
    BlendMode2D blendMode = BlendMode2D::Alpha;
};

struct MaterialSlotEntry2D {
    uint32_t materialBindingId = 0u; // Non-zero; 0 is reserved for built-in default 2D material.
    uint32_t deviceEpoch = 0u;
    rhi::RenderPipelineHandle pipeline{};
    rhi::BindGroupLayoutHandle layout{};
    rhi::BindGroupHandle bindGroup{};
    uint32_t bindGroupSlot = 1u;
    FixedArray<CustomMaterialTextureBinding2D, kMaxCustomMaterialTextures> fixedTextures{};
    uint32_t fixedTextureCount = 0u;
    FixedArray<uint8_t, kMaxCustomMaterialConstantBytes> constantBytes{};
    uint32_t constantByteCount = 0u;
    BlendMode2D blendMode = BlendMode2D::Alpha;
    uint64_t contentHash = 0u;

    [[nodiscard]] bool Matches(const CustomMaterialDesc2D& desc) const noexcept;
    [[nodiscard]] Span<const uint8_t> Constants() const noexcept {
        return Span<const uint8_t>(constantBytes.Data(), constantByteCount);
    }
};

// Bounded registry for custom 2D fragment material slots (RFC-0012 Pillar 3, docs/renderer-2d.md §4).
// - Deduplicates identical material binding snapshots by full structural equality (never hash-only).
// - Isolates fixed material texture channels so SelectTextureSlotVariant deducts reservedMaterialTextures.
// - Steady-state zero heap allocations after Initialize().
class MaterialSlotTable2D {
public:
    MaterialSlotTable2D() noexcept = default;
    ~MaterialSlotTable2D() = default;
    MaterialSlotTable2D(const MaterialSlotTable2D&) = delete;
    MaterialSlotTable2D& operator=(const MaterialSlotTable2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t maxSlots = 128u) noexcept;
    void Reset() noexcept;
    void InvalidateEpoch(uint32_t deviceEpoch) noexcept;

    [[nodiscard]] Result<uint32_t> RegisterOrFind(const CustomMaterialDesc2D& desc) noexcept;
    [[nodiscard]] Result<void> Unregister(uint32_t materialBindingId) noexcept;
    [[nodiscard]] const MaterialSlotEntry2D* Find(uint32_t materialBindingId,
                                                  uint32_t expectedEpoch = 0u) const noexcept;

    [[nodiscard]] uint32_t ReservedMaterialTexturesFor(uint32_t materialBindingId) const noexcept;
    [[nodiscard]] uint32_t MaxReservedMaterialTextures() const noexcept;
    [[nodiscard]] size_t ActiveCount() const noexcept { return m_entries.Size(); }
    [[nodiscard]] size_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

private:
    Array<MaterialSlotEntry2D> m_entries;
    size_t m_capacity = 0u;
    uint32_t m_nextId = 1u;
    bool m_initialized = false;
};

} // namespace nova::render
