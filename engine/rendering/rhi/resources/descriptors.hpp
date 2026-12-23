#pragma once

#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/error.hpp"
#include "text/string.hpp"

namespace nova::rhi {

inline constexpr u64 kBufferSizeAlignment = 4;

struct BufferDesc {
    StringView label;
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::Auto;
    u64 size = 0;
};

struct NormalizedBufferDesc {
    BufferUsage usage = BufferUsage::None;
    MemoryType memory = MemoryType::GPUOnly;
    u64 size = 0;
};

[[nodiscard]] Result<void> NormalizeBufferDesc(const BufferDesc& desc, const Limits& limits,
                                               NormalizedBufferDesc& out) noexcept;

struct TextureDesc {
    StringView label;
    TextureDimension dimension = TextureDimension::Dim2D;
    Format format = Format::Undefined;
    Extent3D extent{};
    u32 mipLevels = 0;
    u32 arrayLayers = 1;
    u32 sampleCount = 1;
    TextureUsage usage = TextureUsage::Sampled;
    // Optional native allocation hint. Does not clear content, change pass semantics,
    // or participate in logical view compatibility.
    bool hasOptimizedClearColor = false;
    ColorF optimizedClearColor{};
};

struct NormalizedTextureDesc {
    TextureDimension dimension = TextureDimension::Dim2D;
    Format format = Format::Undefined;
    Extent3D extent{};
    u32 mipLevels = 1;
    u32 arrayLayers = 1;
    u32 sampleCount = 1;
    TextureUsage usage = TextureUsage::Sampled;
};

[[nodiscard]] u32 ComputeMaxMipLevels(const Extent3D& extent, TextureDimension dimension) noexcept;
[[nodiscard]] Result<void> NormalizeTextureDesc(const TextureDesc& desc, const Limits& limits,
                                                NormalizedTextureDesc& out) noexcept;
[[nodiscard]] Result<void> ComputeMipExtent(const NormalizedTextureDesc& desc, u32 mipLevel,
                                            Extent3D& out) noexcept;
[[nodiscard]] Result<void> ComputeTextureByteSize(const NormalizedTextureDesc& desc, u64& outBytes) noexcept;
[[nodiscard]] bool TextureFormatSupportsAspect(Format format, TextureAspect aspect) noexcept;

struct BufferTextureCopyLayout {
    u64 tightRowBytes = 0;
    u64 bytesPerRow = 0;
    u64 rowsPerImage = 0;
    u64 requiredBytes = 0;
};

[[nodiscard]] Result<void> ValidateBufferTextureCopyLayout(
        const NormalizedTextureDesc& texDesc, u32 mipLevel, u32 arrayLayer, Origin3D origin, Extent3D extent,
        u32 bytesPerRow, u32 rowsPerImage, bool requireExplicitMultiRowStride, bool checkCompressedAlignment,
        BufferTextureCopyLayout& out) noexcept;

struct TextureViewDesc {
    StringView label;
    TextureViewType viewType = TextureViewType::Default;
    SubresourceRange range{};
};

struct NormalizedTextureViewDesc {
    TextureViewType viewType = TextureViewType::D2;
    SubresourceRange range{};
};

[[nodiscard]] Result<void> NormalizeTextureViewDesc(const NormalizedTextureDesc& texture,
                                                    const TextureViewDesc& desc,
                                                    NormalizedTextureViewDesc& out) noexcept;
[[nodiscard]] u64 HashTextureViewDesc(const NormalizedTextureViewDesc& desc) noexcept;

struct SamplerDesc {
    StringView label;
    FilterMode minFilter = FilterMode::Nearest;
    FilterMode magFilter = FilterMode::Nearest;
    FilterMode mipmapFilter = FilterMode::Nearest;
    AddressMode addressU = AddressMode::ClampToEdge;
    AddressMode addressV = AddressMode::ClampToEdge;
    AddressMode addressW = AddressMode::ClampToEdge;
    float mipLodBias = 0.0f;
    float maxAnisotropy = 1.0f;
    bool compareEnabled = false;
    CompareOp compare = CompareOp::Always;
};

struct NormalizedSamplerDesc {
    FilterMode minFilter = FilterMode::Nearest;
    FilterMode magFilter = FilterMode::Nearest;
    FilterMode mipmapFilter = FilterMode::Nearest;
    AddressMode addressU = AddressMode::ClampToEdge;
    AddressMode addressV = AddressMode::ClampToEdge;
    AddressMode addressW = AddressMode::ClampToEdge;
    float mipLodBias = 0.0f;
    float maxAnisotropy = 1.0f;
    bool compareEnabled = false;
    CompareOp compare = CompareOp::Always;
};

[[nodiscard]] Result<void> NormalizeSamplerDesc(const SamplerDesc& desc, NormalizedSamplerDesc& out) noexcept;
[[nodiscard]] u64 HashSamplerDesc(const NormalizedSamplerDesc& desc) noexcept;
[[nodiscard]] bool SamplerDescEqual(const NormalizedSamplerDesc& a, const NormalizedSamplerDesc& b) noexcept;

struct ShaderModuleDesc {
    StringView label;
    ShaderStage stage = ShaderStage::None;
    StringView entryPoint;
    StringView source;
    // Metal only. Bindings and 32-byte SHA-256 of the offline library are borrowed
    // until CreateShaderModule returns. Other backends leave both spans empty.
    Span<const MetalBindingRemap> metalBindings{};
    Span<const u8> payloadDigest{};
};

struct NormalizedShaderModuleDesc {
    ShaderStage stage = ShaderStage::None;
    String entryPoint;
    String source;
};

[[nodiscard]] Result<void> NormalizeShaderModuleDesc(const ShaderModuleDesc& desc, AllocatorContext allocator,
                                                     NormalizedShaderModuleDesc& out) noexcept;

[[nodiscard]] inline bool IsPowerOfTwoU32(u32 value) noexcept { return value != 0 && (value & (value - 1)) == 0; }

} // namespace nova::rhi
