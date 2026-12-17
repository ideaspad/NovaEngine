#pragma once

#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "text/string.hpp"

namespace nova::rhi {

enum class BindingType : u8 {
    UniformBuffer = 0,
    StorageBuffer,
    ReadOnlyStorageBuffer,
    SampledTexture,
    StorageTexture,
    Sampler,
};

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

    [[nodiscard]] static BindGroupResource FromBuffer(BufferHandle buffer, u64 byteOffset = 0,
                                                      u64 byteSize = UINT64_MAX) noexcept {
        BindGroupResource resource;
        resource.kind = Kind::Buffer;
        resource.handle = buffer.value;
        resource.offset = byteOffset;
        resource.size = byteSize;
        return resource;
    }
    [[nodiscard]] static BindGroupResource FromTextureView(TextureViewHandle view) noexcept {
        BindGroupResource resource;
        resource.kind = Kind::TextureView;
        resource.handle = view.value;
        return resource;
    }
    [[nodiscard]] static BindGroupResource FromSampler(SamplerHandle sampler) noexcept {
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

} // namespace nova::rhi
