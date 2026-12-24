#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"

namespace nova::rhi {

inline constexpr u32 kMaxRemapSlotCount = 65535u;
inline constexpr ShaderStage kValidBindingShaderStageMask =
        ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute;

enum class BindingType : u8 {
    UniformBuffer = 0,
    StorageBuffer,
    ReadOnlyStorageBuffer,
    SampledTexture,
    StorageTexture,
    Sampler,
};

[[nodiscard]] constexpr bool IsKnownBindingType(BindingType type) noexcept {
    return static_cast<u8>(type) <= static_cast<u8>(BindingType::Sampler);
}

[[nodiscard]] constexpr bool BindingTypeUsesTextureUnit(BindingType type) noexcept {
    return type == BindingType::SampledTexture || type == BindingType::StorageTexture ||
           type == BindingType::Sampler;
}

[[nodiscard]] constexpr bool BindingTypeIsBuffer(BindingType type) noexcept {
    return type == BindingType::UniformBuffer || type == BindingType::StorageBuffer ||
           type == BindingType::ReadOnlyStorageBuffer;
}

[[nodiscard]] constexpr bool IsValidBindingVisibility(ShaderStage visibility) noexcept {
    return visibility != ShaderStage::None &&
           (static_cast<u32>(visibility) & ~static_cast<u32>(kValidBindingShaderStageMask)) == 0u;
}

[[nodiscard]] inline const char* BindingTypeName(BindingType type) noexcept {
    switch (type) {
        case BindingType::UniformBuffer: return "UniformBuffer";
        case BindingType::StorageBuffer: return "StorageBuffer";
        case BindingType::ReadOnlyStorageBuffer: return "ReadOnlyStorageBuffer";
        case BindingType::SampledTexture: return "SampledTexture";
        case BindingType::StorageTexture: return "StorageTexture";
        case BindingType::Sampler: return "Sampler";
    }
    return "Unknown";
}

[[nodiscard]] inline const char* BindingGroupName(u32 group) noexcept {
    switch (group) {
        case 0: return "Global/Frame";
        case 1: return "Pass";
        case 2: return "Material";
        case 3: return "Draw/Object";
        default: return "Extra";
    }
}

struct BindingLayoutEntry {
    u32 binding = 0;
    BindingType type = BindingType::UniformBuffer;
    ShaderStage visibility = ShaderStage::Vertex | ShaderStage::Fragment;
    u32 count = 1;
};

struct BindGroupLayoutDesc {
    StringView label;
    u32 group = 0;
    Span<const BindingLayoutEntry> entries;
};

struct NormalizedBindGroupLayoutDesc {
    u32 group = 0;
    Array<BindingLayoutEntry> entries;
    u64 hash = 0;
};

[[nodiscard]] u64 HashBindGroupLayout(u32 group, Span<const BindingLayoutEntry> sortedEntries) noexcept;
[[nodiscard]] Result<void> ValidateAndNormalizeBindGroupLayout(const BindGroupLayoutDesc& desc, const Limits& limits,
                                                              NormalizedBindGroupLayoutDesc& out,
                                                              String* outDiagnostic = nullptr) noexcept;

struct RemapBinding {
    u32 group = 0;
    u32 binding = 0;
    BindingType type = BindingType::UniformBuffer;
    ShaderStage visibility = ShaderStage::None;
    u32 count = 1;
    u32 flattenedSlot = 0;
    u32 textureUnit = 0;
    u32 uniformBlock = 0;
    bool usesTextureUnit = false;
};

struct BackendBindingRemap {
    u64 layoutHash = 0;
    u32 group = 0;
    Array<RemapBinding> bindings;
    u32 textureUnitsUsed = 0;
    u32 uniformBlocksUsed = 0;
    u32 flattenedSlotsUsed = 0;
};

[[nodiscard]] Result<void> BuildBackendBindingRemap(const NormalizedBindGroupLayoutDesc& layout,
                                                    const Limits& limits, BackendBindingRemap& out,
                                                    String* outDiagnostic = nullptr) noexcept;
[[nodiscard]] Result<void> ValidateBackendBindingRemap(const BackendBindingRemap& remap,
                                                       const NormalizedBindGroupLayoutDesc& layout,
                                                       String* outDiagnostic = nullptr) noexcept;

struct BindGroupResource {
    enum class Kind : u8 {
        Buffer = 0,
        TextureView,
        Sampler,
    };
    Kind kind = Kind::Buffer;
    u64 handle = 0;
    u64 offset = 0;
    u64 size = UINT64_MAX;

    [[nodiscard]] static constexpr BindGroupResource FromBuffer(BufferHandle buffer, u64 byteOffset = 0,
                                                                u64 byteSize = UINT64_MAX) noexcept {
        BindGroupResource resource;
        resource.kind = Kind::Buffer;
        resource.handle = buffer.value;
        resource.offset = byteOffset;
        resource.size = byteSize;
        return resource;
    }
    [[nodiscard]] static constexpr BindGroupResource FromTextureView(TextureViewHandle view) noexcept {
        BindGroupResource resource;
        resource.kind = Kind::TextureView;
        resource.handle = view.value;
        return resource;
    }
    [[nodiscard]] static constexpr BindGroupResource FromSampler(SamplerHandle sampler) noexcept {
        BindGroupResource resource;
        resource.kind = Kind::Sampler;
        resource.handle = sampler.value;
        return resource;
    }
};

struct BindGroupEntry {
    u32 binding = 0;
    BindGroupResource resource{};
};

struct BindGroupDesc {
    StringView label;
    BindGroupLayoutHandle layout{};
    Span<const BindGroupEntry> entries;
};

struct NormalizedBindGroupEntry {
    u32 binding = 0;
    BindGroupResource resource{};
};

struct PipelineLayoutDesc {
    StringView label;
    Span<const BindGroupLayoutHandle> layouts;
};

[[nodiscard]] Result<void> NormalizeBindGroupDesc(const BindGroupDesc& desc,
                                                  const NormalizedBindGroupLayoutDesc& layout,
                                                  const Limits& limits, Array<NormalizedBindGroupEntry>& outEntries,
                                                  String* outDiagnostic = nullptr) noexcept;

[[nodiscard]] constexpr bool IsKnownBindGroupResourceKind(BindGroupResource::Kind kind) noexcept {
    return static_cast<u8>(kind) <= static_cast<u8>(BindGroupResource::Kind::Sampler);
}

[[nodiscard]] constexpr bool BindingTypeMatchesResourceKind(BindingType type, BindGroupResource::Kind kind) noexcept {
    switch (type) {
        case BindingType::UniformBuffer:
        case BindingType::StorageBuffer:
        case BindingType::ReadOnlyStorageBuffer:
            return kind == BindGroupResource::Kind::Buffer;
        case BindingType::SampledTexture:
        case BindingType::StorageTexture:
            return kind == BindGroupResource::Kind::TextureView;
        case BindingType::Sampler:
            return kind == BindGroupResource::Kind::Sampler;
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidBindingLayoutEntryBasic(const BindingLayoutEntry& entry) noexcept {
    return IsKnownBindingType(entry.type) && IsValidBindingVisibility(entry.visibility) && entry.count > 0u &&
           entry.count <= kMaxRemapSlotCount;
}

[[nodiscard]] constexpr bool IsValidBindGroupLayoutDescBasic(const BindGroupLayoutDesc& desc,
                                                             const Limits& limits) noexcept {
    return desc.group < limits.maxBindGroups && (desc.entries.Size() == 0 || desc.entries.Data() != nullptr) &&
           desc.entries.Size() <= limits.maxBindingsPerBindGroup;
}

[[nodiscard]] constexpr bool IsValidRemapBindingBasic(const RemapBinding& remap) noexcept {
    if (!IsKnownBindingType(remap.type) || !IsValidBindingVisibility(remap.visibility) || remap.count == 0u ||
        remap.count > kMaxRemapSlotCount) {
        return false;
    }
    if (remap.usesTextureUnit != BindingTypeUsesTextureUnit(remap.type)) {
        return false;
    }
    if (remap.usesTextureUnit && remap.textureUnit > kMaxRemapSlotCount - remap.count) {
        return false;
    }
    if (remap.type == BindingType::UniformBuffer && remap.uniformBlock > kMaxRemapSlotCount - remap.count) {
        return false;
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidBindGroupResourceRange(const BindGroupResource& resource, u64 maxBindingSize,
                                                           u64 maxBufferSize, u32 minOffsetAlignment) noexcept {
    if (!IsKnownBindGroupResourceKind(resource.kind) || !IsValidPackedHandleRaw(resource.handle)) {
        return false;
    }
    if (resource.kind != BindGroupResource::Kind::Buffer) {
        return true;
    }
    if (maxBindingSize == 0u || maxBufferSize == 0u || resource.size == 0u || minOffsetAlignment == 0u) {
        return false;
    }
    if ((resource.offset % minOffsetAlignment) != 0u || resource.offset >= maxBufferSize) {
        return false;
    }
    if (resource.size != UINT64_MAX &&
        (resource.size > maxBindingSize || resource.size > maxBufferSize ||
         resource.offset > maxBufferSize - resource.size)) {
        return false;
    }
    return true;
}

[[nodiscard]] constexpr bool IsValidBindGroupDescBasic(const BindGroupDesc& desc) noexcept {
    return desc.layout.IsPackedValid() && (desc.entries.Size() == 0 || desc.entries.Data() != nullptr);
}

[[nodiscard]] constexpr bool IsValidPipelineLayoutDescBasic(const PipelineLayoutDesc& desc,
                                                            const Limits& limits) noexcept {
    return desc.layouts.Size() <= limits.maxBindGroups &&
           (desc.layouts.Size() == 0 || desc.layouts.Data() != nullptr);
}

// ABI / layout, enum, ownership, and constexpr guard invariants (portable across x64 and wasm32).
static_assert(sizeof(BindingType) == sizeof(u8) && std::is_same_v<std::underlying_type_t<BindingType>, u8>,
              "BindingType must remain 8-bit");
static_assert(static_cast<u8>(BindingType::UniformBuffer) == 0u &&
                      static_cast<u8>(BindingType::StorageBuffer) == 1u &&
                      static_cast<u8>(BindingType::ReadOnlyStorageBuffer) == 2u &&
                      static_cast<u8>(BindingType::SampledTexture) == 3u &&
                      static_cast<u8>(BindingType::StorageTexture) == 4u &&
                      static_cast<u8>(BindingType::Sampler) == 5u,
              "BindingType enumerator values must not drift");

static_assert(sizeof(BindGroupResource::Kind) == sizeof(u8) &&
                      std::is_same_v<std::underlying_type_t<BindGroupResource::Kind>, u8>,
              "BindGroupResource::Kind must remain 8-bit");
static_assert(static_cast<u8>(BindGroupResource::Kind::Buffer) == 0u &&
                      static_cast<u8>(BindGroupResource::Kind::TextureView) == 1u &&
                      static_cast<u8>(BindGroupResource::Kind::Sampler) == 2u,
              "BindGroupResource::Kind enumerator values must not drift");

static_assert(std::is_trivially_copyable_v<BindingLayoutEntry> && std::is_standard_layout_v<BindingLayoutEntry> &&
                      std::is_trivially_destructible_v<BindingLayoutEntry>,
              "BindingLayoutEntry must remain trivially copyable and standard layout");
static_assert(sizeof(BindingLayoutEntry) == 16u && alignof(BindingLayoutEntry) == 4u,
              "BindingLayoutEntry ABI layout mismatch");
static_assert(offsetof(BindingLayoutEntry, binding) == 0u && offsetof(BindingLayoutEntry, type) == 4u &&
                      offsetof(BindingLayoutEntry, visibility) == 8u && offsetof(BindingLayoutEntry, count) == 12u,
              "BindingLayoutEntry field offsets mismatch");

static_assert(std::is_trivially_copyable_v<RemapBinding> && std::is_standard_layout_v<RemapBinding> &&
                      std::is_trivially_destructible_v<RemapBinding>,
              "RemapBinding must remain trivially copyable and standard layout");
static_assert(sizeof(RemapBinding) == 36u && alignof(RemapBinding) == 4u, "RemapBinding ABI layout mismatch");
static_assert(offsetof(RemapBinding, group) == 0u && offsetof(RemapBinding, binding) == 4u &&
                      offsetof(RemapBinding, type) == 8u && offsetof(RemapBinding, visibility) == 12u &&
                      offsetof(RemapBinding, count) == 16u && offsetof(RemapBinding, flattenedSlot) == 20u &&
                      offsetof(RemapBinding, textureUnit) == 24u && offsetof(RemapBinding, uniformBlock) == 28u &&
                      offsetof(RemapBinding, usesTextureUnit) == 32u,
              "RemapBinding field offsets mismatch");

static_assert(std::is_trivially_copyable_v<BindGroupResource> && std::is_standard_layout_v<BindGroupResource> &&
                      std::is_trivially_destructible_v<BindGroupResource>,
              "BindGroupResource must remain trivially copyable and standard layout");
static_assert(sizeof(BindGroupResource) == 32u && alignof(BindGroupResource) == 8u,
              "BindGroupResource ABI layout mismatch");
static_assert(offsetof(BindGroupResource, kind) == 0u && offsetof(BindGroupResource, handle) == 8u &&
                      offsetof(BindGroupResource, offset) == 16u && offsetof(BindGroupResource, size) == 24u,
              "BindGroupResource field offsets mismatch");

static_assert(std::is_trivially_copyable_v<BindGroupEntry> && std::is_standard_layout_v<BindGroupEntry> &&
                      std::is_trivially_destructible_v<BindGroupEntry>,
              "BindGroupEntry must remain trivially copyable and standard layout");
static_assert(sizeof(BindGroupEntry) == 40u && alignof(BindGroupEntry) == 8u, "BindGroupEntry ABI layout mismatch");
static_assert(offsetof(BindGroupEntry, binding) == 0u && offsetof(BindGroupEntry, resource) == 8u,
              "BindGroupEntry field offsets mismatch");

static_assert(std::is_trivially_copyable_v<NormalizedBindGroupEntry> &&
                      std::is_standard_layout_v<NormalizedBindGroupEntry> &&
                      std::is_trivially_destructible_v<NormalizedBindGroupEntry>,
              "NormalizedBindGroupEntry must remain trivially copyable and standard layout");
static_assert(sizeof(NormalizedBindGroupEntry) == 40u && alignof(NormalizedBindGroupEntry) == 8u,
              "NormalizedBindGroupEntry ABI layout mismatch");

static_assert(std::is_trivially_copyable_v<BindGroupLayoutDesc> && std::is_standard_layout_v<BindGroupLayoutDesc> &&
                      std::is_trivially_destructible_v<BindGroupLayoutDesc>,
              "BindGroupLayoutDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<BindGroupDesc> && std::is_standard_layout_v<BindGroupDesc> &&
                      std::is_trivially_destructible_v<BindGroupDesc>,
              "BindGroupDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<PipelineLayoutDesc> && std::is_standard_layout_v<PipelineLayoutDesc> &&
                      std::is_trivially_destructible_v<PipelineLayoutDesc>,
              "PipelineLayoutDesc must remain trivially copyable and standard layout");

static_assert(!std::is_copy_constructible_v<NormalizedBindGroupLayoutDesc> &&
                      !std::is_copy_assignable_v<NormalizedBindGroupLayoutDesc> &&
                      std::is_nothrow_move_constructible_v<NormalizedBindGroupLayoutDesc> &&
                      std::is_nothrow_move_assignable_v<NormalizedBindGroupLayoutDesc>,
              "NormalizedBindGroupLayoutDesc must remain non-copyable and nothrow movable");
static_assert(!std::is_copy_constructible_v<BackendBindingRemap> && !std::is_copy_assignable_v<BackendBindingRemap> &&
                      std::is_nothrow_move_constructible_v<BackendBindingRemap> &&
                      std::is_nothrow_move_assignable_v<BackendBindingRemap>,
              "BackendBindingRemap must remain non-copyable and nothrow movable");

static_assert(IsKnownBindingType(BindingType::UniformBuffer) && IsKnownBindingType(BindingType::Sampler) &&
              !IsKnownBindingType(static_cast<BindingType>(6u)));
static_assert(IsKnownBindGroupResourceKind(BindGroupResource::Kind::Buffer) &&
              IsKnownBindGroupResourceKind(BindGroupResource::Kind::Sampler) &&
              !IsKnownBindGroupResourceKind(static_cast<BindGroupResource::Kind>(3u)));
static_assert(BindingTypeMatchesResourceKind(BindingType::UniformBuffer, BindGroupResource::Kind::Buffer) &&
              !BindingTypeMatchesResourceKind(BindingType::UniformBuffer, BindGroupResource::Kind::Sampler) &&
              BindingTypeMatchesResourceKind(BindingType::SampledTexture, BindGroupResource::Kind::TextureView) &&
              BindingTypeMatchesResourceKind(BindingType::Sampler, BindGroupResource::Kind::Sampler));
static_assert(IsValidBindingLayoutEntryBasic(BindingLayoutEntry{}) &&
              !IsValidBindingLayoutEntryBasic(BindingLayoutEntry{0u, BindingType::UniformBuffer, ShaderStage::None, 1u}) &&
              !IsValidBindingLayoutEntryBasic(BindingLayoutEntry{0u, BindingType::UniformBuffer, ShaderStage::Vertex, 0u}));
static_assert(IsValidRemapBindingBasic(
        RemapBinding{0u, 0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u, 0u, 0u, 0u, false}));
static_assert(!IsValidRemapBindingBasic(
        RemapBinding{0u, 0u, BindingType::UniformBuffer, ShaderStage::Vertex, 1u, 0u, 0u, kMaxRemapSlotCount, false}));
static_assert(IsValidBindGroupResourceRange(
        BindGroupResource::FromBuffer(MakeHandle<BufferTag>(1u, 1u, 1u), 256u, 256u), 16384u, 65536u, 256u));
static_assert(!IsValidBindGroupResourceRange(
        BindGroupResource::FromBuffer(MakeHandle<BufferTag>(1u, 1u, 1u), 256u, 0u), 16384u, 65536u, 256u));
static_assert(!IsValidBindGroupResourceRange(
        BindGroupResource::FromBuffer(MakeHandle<BufferTag>(1u, 1u, 1u), 128u, 256u), 16384u, 65536u, 256u));
static_assert(!IsValidBindGroupResourceRange(
        BindGroupResource::FromBuffer(MakeHandle<BufferTag>(1u, 1u, 1u), UINT64_MAX - 16u, 256u), 16384u, 65536u,
        256u));

} // namespace nova::rhi
