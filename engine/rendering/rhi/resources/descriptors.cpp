#include "resources/descriptors.hpp"

#include <cmath>
#include <string.h>
#include <utility>

#include "hash/hash.hpp"
#include "memory/capacity.hpp"
#include "resources/format.hpp"

namespace nova::rhi {

namespace {

[[nodiscard]] bool IsFiniteFloat(float value) noexcept {
    return value == value && value > -1.0e30f && value < 1.0e30f;
}

[[nodiscard]] u64 AlignUpU64(u64 value, u64 alignment, bool& ok) noexcept {
    ok = false;
    if (!IsPowerOfTwoU32(static_cast<u32>(alignment)) || alignment > 0x100000u) {
        return 0;
    }
    const u64 mask = alignment - 1u;
    if (value > UINT64_MAX - mask) {
        return 0;
    }
    ok = true;
    return (value + mask) & ~mask;
}

[[nodiscard]] bool TryAddU64(u64 a, u64 b, u64& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] bool TryMulU64(u64 a, u64 b, u64& out) noexcept {
    if (a != 0 && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

} // namespace

Result<void> NormalizeBufferDesc(const BufferDesc& desc, const Limits& limits, NormalizedBufferDesc& out) noexcept {
    const u32 usageBits = static_cast<u32>(desc.usage);
    constexpr u32 kKnownUsage = static_cast<u32>(BufferUsage::CopySrc) | static_cast<u32>(BufferUsage::CopyDst) |
                                static_cast<u32>(BufferUsage::Vertex) | static_cast<u32>(BufferUsage::Index) |
                                static_cast<u32>(BufferUsage::Uniform) | static_cast<u32>(BufferUsage::Storage) |
                                static_cast<u32>(BufferUsage::Indirect) | static_cast<u32>(BufferUsage::MapRead) |
                                static_cast<u32>(BufferUsage::MapWrite) |
                                static_cast<u32>(BufferUsage::AccelerationStructure);
    if (usageBits == 0u || (usageBits & ~kKnownUsage) != 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "invalid or empty usage", 1));
    }
    if (desc.size == 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "buffer size is zero", 2));
    }
    if (HasUsage(desc.usage, BufferUsage::MapRead) && HasUsage(desc.usage, BufferUsage::MapWrite)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "MapRead and MapWrite cannot be combined", 3));
    }
    MemoryType memory = desc.memory;
    if (memory == MemoryType::Auto) {
        if (HasUsage(desc.usage, BufferUsage::MapRead)) {
            memory = MemoryType::GPUToCPU;
        } else if (HasUsage(desc.usage, BufferUsage::MapWrite)) {
            memory = MemoryType::CPUToGPU;
        } else {
            memory = MemoryType::GPUOnly;
        }
    } else if (memory == MemoryType::GPUToCPU) {
        if (!HasUsage(desc.usage, BufferUsage::MapRead)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "GPUToCPU requires MapRead usage", 4));
        }
    } else if (memory == MemoryType::CPUToGPU) {
        if (!HasUsage(desc.usage, BufferUsage::MapWrite) && !HasUsage(desc.usage, BufferUsage::CopyDst)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "CPUToGPU requires MapWrite or CopyDst usage", 5));
        }
    } else if (memory != MemoryType::GPUOnly) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "unknown buffer memory type", 5));
    }
    if (memory == MemoryType::GPUOnly &&
        (HasUsage(desc.usage, BufferUsage::MapRead) || HasUsage(desc.usage, BufferUsage::MapWrite))) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.BufferDesc", "GPUOnly memory cannot be mapped", 6));
    }
    bool alignedOk = false;
    const u64 alignedSize = AlignUpU64(desc.size, kBufferSizeAlignment, alignedOk);
    if (!alignedOk || alignedSize > limits.maxBufferSize) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.BufferDesc", "buffer size exceeds maxBufferSize or overflows", 7));
    }
    NormalizedBufferDesc normalized;
    normalized.usage = desc.usage;
    normalized.memory = memory;
    normalized.size = alignedSize;
    out = normalized;
    return Result<void>::Success();
}

u32 ComputeMaxMipLevels(const Extent3D& extent, TextureDimension dimension) noexcept {
    u32 size = extent.width;
    if (extent.height > size) {
        size = extent.height;
    }
    if (dimension == TextureDimension::Dim3D && extent.depth > size) {
        size = extent.depth;
    }
    u32 levels = 1;
    while (size > 1) {
        size >>= 1;
        ++levels;
    }
    return levels;
}

Result<void> NormalizeTextureDesc(const TextureDesc& desc, const Limits& limits,
                                  NormalizedTextureDesc& out) noexcept {
    if (!IsKnownFormat(desc.format) || desc.format == Format::Undefined) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "unknown texture format", 1));
    }
    if (desc.extent.width == 0 || desc.extent.height == 0 || desc.extent.depth == 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "zero extent", 2));
    }
    if (desc.extent.width > limits.maxTextureDimension2D || desc.extent.height > limits.maxTextureDimension2D) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.TextureDesc", "2D texture extent exceeds device limits", 3));
    }
    if (desc.extent.depth > limits.maxTextureDimension3D) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.TextureDesc", "3D texture depth exceeds device limits", 4));
    }
    if (desc.dimension == TextureDimension::Dim1D) {
        if (desc.extent.height != 1 || desc.extent.depth != 1) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "1D texture requires height=1 depth=1", 5));
        }
    } else if (desc.dimension == TextureDimension::Dim2D) {
        if (desc.extent.depth != 1) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "2D texture requires depth=1", 6));
        }
    } else if (desc.dimension == TextureDimension::Dim3D) {
        if (desc.arrayLayers != 1) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "3D texture requires arrayLayers=1", 7));
        }
    } else {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "invalid dimension", 8));
    }
    if (desc.arrayLayers == 0 || desc.arrayLayers > limits.maxTextureArrayLayers) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.TextureDesc", "arrayLayers exceeds limits", 9));
    }
    const FormatInfo info = GetFormatInfo(desc.format);
    const FormatCapabilities caps = GetFormatCapabilities(desc.format, DeviceTier::Tier1);
    if (info.compressed) {
        if (desc.dimension != TextureDimension::Dim2D || desc.extent.depth != 1) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "compressed format requires 2D texture", 10));
        }
        if ((desc.extent.width % info.blockWidth) != 0 || (desc.extent.height % info.blockHeight) != 0) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "compressed extent must be block aligned", 11));
        }
    }
    const u32 maxMips = ComputeMaxMipLevels(desc.extent, desc.dimension);
    u32 mipLevels = desc.mipLevels;
    if (mipLevels == 0) {
        mipLevels = maxMips;
    }
    if (mipLevels == 0 || mipLevels > maxMips) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "mipLevels exceeds maximum mip chain", 12));
    }
    const u32 usageBits = static_cast<u32>(desc.usage);
    constexpr u32 kKnownUsage = static_cast<u32>(TextureUsage::Sampled) |
                                static_cast<u32>(TextureUsage::ColorAttachment) |
                                static_cast<u32>(TextureUsage::DepthStencilAttachment) |
                                static_cast<u32>(TextureUsage::Storage) | static_cast<u32>(TextureUsage::CopySrc) |
                                static_cast<u32>(TextureUsage::CopyDst) | static_cast<u32>(TextureUsage::Present);
    if (usageBits == 0u || (usageBits & ~kKnownUsage) != 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "invalid or empty texture usage", 13));
    }
    if (desc.sampleCount != 1 && desc.sampleCount != 2 && desc.sampleCount != 4 && desc.sampleCount != 8) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "unsupported sample count", 14));
    }
    u32 sampleBit = 0;
    if (desc.sampleCount == 1) {
        sampleBit = 1u << 0;
    } else if (desc.sampleCount == 2) {
        sampleBit = 1u << 1;
    } else if (desc.sampleCount == 4) {
        sampleBit = 1u << 2;
    } else if (desc.sampleCount == 8) {
        sampleBit = 1u << 3;
    }
    if ((caps.msaaSampleMask & static_cast<u8>(sampleBit)) == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.TextureDesc", "sample count not supported by format", 15));
    }
    if (HasUsage(desc.usage, TextureUsage::Sampled) && !caps.sampled) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.TextureDesc", "format cannot be sampled", 16));
    }
    if (HasUsage(desc.usage, TextureUsage::ColorAttachment)) {
        if (!IsColorFormat(desc.format) || !caps.renderAttachment) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.TextureDesc", "format cannot be a color attachment", 17));
        }
    }
    if (HasUsage(desc.usage, TextureUsage::DepthStencilAttachment)) {
        if (!info.depth && !info.stencil) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.TextureDesc", "format is not a depth/stencil format", 18));
        }
        if (!caps.renderAttachment) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.TextureDesc", "depth/stencil format is not attachable", 19));
        }
    }
    if (HasUsage(desc.usage, TextureUsage::Storage) && !caps.storage) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.TextureDesc", "format does not support storage usage", 20));
    }
    if (HasUsage(desc.usage, TextureUsage::Present)) {
        if (!IsColorFormat(desc.format) || desc.format == Format::D16Unorm || !caps.renderAttachment) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "format cannot be presented", 21));
        }
        if (desc.sampleCount != 1) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "present texture must be single-sampled", 22));
        }
    }
    if (desc.sampleCount > 1) {
        if (HasUsage(desc.usage, TextureUsage::Storage) || HasUsage(desc.usage, TextureUsage::CopyDst) ||
            HasUsage(desc.usage, TextureUsage::Sampled)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "multisampled texture cannot be sampled/storage/copy-dst", 23));
        }
    }
    if (desc.sampleCount > 1 && mipLevels > 1) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureDesc", "multisampled texture must have one mip level", 24));
    }
    if (desc.hasOptimizedClearColor) {
        const ColorF& color = desc.optimizedClearColor;
        if (!HasUsage(desc.usage, TextureUsage::ColorAttachment) ||
            HasUsage(desc.usage, TextureUsage::DepthStencilAttachment) ||
            !IsColorFormat(desc.format) || !caps.renderAttachment ||
            !std::isfinite(color.r) || !std::isfinite(color.g) ||
            !std::isfinite(color.b) || !std::isfinite(color.a)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(
                ErrorCode::InvalidArgument, "RHI.TextureDesc", "invalid optimized clear color or usage", 25));
        }
    }
    NormalizedTextureDesc normalized;
    normalized.dimension = desc.dimension;
    normalized.format = desc.format;
    normalized.extent = desc.extent;
    normalized.mipLevels = mipLevels;
    normalized.arrayLayers = desc.arrayLayers;
    normalized.sampleCount = desc.sampleCount;
    normalized.usage = desc.usage;
    out = normalized;
    return Result<void>::Success();
}

Result<void> ComputeMipExtent(const NormalizedTextureDesc& desc, u32 mipLevel, Extent3D& out) noexcept {
    if (mipLevel >= 32u || mipLevel >= desc.mipLevels) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Texture", "mip level out of range", 1));
    }
    Extent3D extent;
    extent.width = desc.extent.width >> mipLevel;
    extent.height = desc.extent.height >> mipLevel;
    extent.depth = desc.extent.depth >> mipLevel;
    if (extent.width == 0) {
        extent.width = 1;
    }
    if (extent.height == 0) {
        extent.height = 1;
    }
    if (extent.depth == 0) {
        extent.depth = 1;
    }
    out = extent;
    return Result<void>::Success();
}

Result<void> ComputeTextureByteSize(const NormalizedTextureDesc& desc, u64& outBytes) noexcept {
    const FormatInfo info = GetFormatInfo(desc.format);
    const u64 blockWidth = info.blockWidth;
    const u64 blockHeight = info.blockHeight;
    const u64 bytesPerBlock = info.bytesPerBlock;
    if (bytesPerBlock == 0) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Texture", "unknown format info", 1));
    }
    u64 total = 0;
    for (u32 mip = 0; mip < desc.mipLevels; ++mip) {
        Extent3D extent{};
        const Result<void> extentResult = ComputeMipExtent(desc, mip, extent);
        if (extentResult.IsErr()) {
            return extentResult;
        }
        u64 blocksX = info.compressed ? (static_cast<u64>(extent.width) + blockWidth - 1u) / blockWidth
                                      : static_cast<u64>(extent.width);
        u64 blocksY = info.compressed ? (static_cast<u64>(extent.height) + blockHeight - 1u) / blockHeight
                                      : static_cast<u64>(extent.height);
        if (info.compressed) {
            if (blocksX == 0) {
                blocksX = 1;
            }
            if (blocksY == 0) {
                blocksY = 1;
            }
        }
        u64 blockLayerBytes = 0;
        u64 levelBytes = 0;
        u64 depthBytes = 0;
        u64 totalBytes = 0;
        const u64 planes = info.depth ? 1u : static_cast<u64>(extent.depth);
        if (!TryMulU64(blocksX, blocksY, blockLayerBytes) ||
            !TryMulU64(blockLayerBytes, bytesPerBlock, levelBytes) ||
            !TryMulU64(levelBytes, planes, depthBytes) ||
            !TryMulU64(depthBytes, desc.arrayLayers, totalBytes)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Texture", "texture size overflow", 3));
        }
        u64 nextTotal = 0;
        if (!TryAddU64(total, totalBytes, nextTotal)) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Texture", "texture size overflow", 4));
        }
        total = nextTotal;
    }
    outBytes = total;
    return Result<void>::Success();
}

bool TextureFormatSupportsAspect(Format format, TextureAspect aspect) noexcept {
    const FormatInfo info = GetFormatInfo(format);
    if (!info.known) {
        return false;
    }
    if (info.depth && info.stencil) {
        return aspect == TextureAspect::Depth || aspect == TextureAspect::Stencil || aspect == TextureAspect::All;
    }
    if (info.depth) {
        return aspect == TextureAspect::Depth || aspect == TextureAspect::All;
    }
    if (info.stencil) {
        return aspect == TextureAspect::Stencil || aspect == TextureAspect::All;
    }
    return aspect == TextureAspect::Color || aspect == TextureAspect::All;
}

Result<void> ValidateBufferTextureCopyLayout(const NormalizedTextureDesc& texDesc, u32 mipLevel, u32 arrayLayer,
                                             Origin3D origin, Extent3D extent, u32 bytesPerRow, u32 rowsPerImage,
                                             bool requireExplicitMultiRowStride, bool checkCompressedAlignment,
                                             BufferTextureCopyLayout& out) noexcept {
    out = BufferTextureCopyLayout{};
    if (extent.width == 0u || extent.height == 0u || extent.depth == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy", "copy extent is zero", 1));
    }
    if (mipLevel >= texDesc.mipLevels || arrayLayer >= texDesc.arrayLayers) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy", "copy mip or layer out of range", 2));
    }
    Extent3D mipExtent{};
    if (ComputeMipExtent(texDesc, mipLevel, mipExtent).IsErr() ||
        origin.x > mipExtent.width || extent.width > mipExtent.width - origin.x ||
        origin.y > mipExtent.height || extent.height > mipExtent.height - origin.y ||
        origin.z > mipExtent.depth || extent.depth > mipExtent.depth - origin.z) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy", "copy region out of bounds", 3));
    }
    const FormatInfo info = GetFormatInfo(texDesc.format);
    if (!info.known || info.blockWidth == 0u || info.blockHeight == 0u || info.bytesPerBlock == 0u) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy", "unknown texture format for copy", 4));
    }
    if (checkCompressedAlignment && info.compressed) {
        if ((origin.x % info.blockWidth) != 0u || (origin.y % info.blockHeight) != 0u ||
            (extent.width % info.blockWidth) != 0u || (extent.height % info.blockHeight) != 0u) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidAlignment, "RHI.Copy", "compressed copy region is not block aligned", 5));
        }
    }
    const u64 blocksX = (static_cast<u64>(extent.width) + info.blockWidth - 1u) / info.blockWidth;
    const u64 blocksY = (static_cast<u64>(extent.height) + info.blockHeight - 1u) / info.blockHeight;
    u64 tightRowBytes = 0;
    if (!TryMulU64(blocksX, info.bytesPerBlock, tightRowBytes)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Copy", "copy row byte size overflow", 6));
    }
    u64 rowStride = bytesPerRow;
    if (rowStride == 0u) {
        if (requireExplicitMultiRowStride) {
            if (extent.height != 1u) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy",
                                                                 "bytesPerRow is required for multi-row copies", 7));
            }
            if (tightRowBytes > UINT32_MAX) {
                return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfCapacity, "RHI.Copy",
                                                                 "copy row exceeds 32-bit bytesPerRow", 8));
            }
        }
        rowStride = tightRowBytes;
    } else if (rowStride < tightRowBytes) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy", "bytesPerRow smaller than tight row bytes", 9));
    }
    const u64 minRows = requireExplicitMultiRowStride ? static_cast<u64>(extent.height) : blocksY;
    const u64 rowCount = rowsPerImage == 0u ? minRows : static_cast<u64>(rowsPerImage);
    if (rowCount < minRows) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Copy", "rowsPerImage smaller than copy height", 10));
    }
    const u64 depthSlices = static_cast<u64>(extent.depth);
    u64 requiredBytes = 0;
    if (depthSlices == 1u) {
        if (minRows == 1u) {
            requiredBytes = tightRowBytes;
        } else {
            u64 fullRowsBytes = 0;
            if (!TryMulU64(minRows - 1u, rowStride, fullRowsBytes) ||
                !TryAddU64(fullRowsBytes, tightRowBytes, requiredBytes)) {
                return Result<void>::Failure(
                        NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Copy", "copy byte size overflow", 11));
            }
        }
    } else {
        u64 sliceStride = 0;
        u64 leadingBytes = 0;
        u64 lastSliceRowsBytes = 0;
        u64 lastSliceBytes = 0;
        if (!TryMulU64(rowCount, rowStride, sliceStride) ||
            !TryMulU64(depthSlices - 1u, sliceStride, leadingBytes) ||
            !TryMulU64(minRows - 1u, rowStride, lastSliceRowsBytes) ||
            !TryAddU64(lastSliceRowsBytes, tightRowBytes, lastSliceBytes) ||
            !TryAddU64(leadingBytes, lastSliceBytes, requiredBytes)) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Copy", "copy total size overflow", 12));
        }
    }
    out.tightRowBytes = tightRowBytes;
    out.bytesPerRow = rowStride;
    out.rowsPerImage = rowCount;
    out.requiredBytes = requiredBytes;
    return Result<void>::Success();
}

Result<void> NormalizeTextureViewDesc(const NormalizedTextureDesc& texture, const TextureViewDesc& desc,
                                      NormalizedTextureViewDesc& out) noexcept {
    const SubresourceRange range = desc.range;
    if (range.mipLevelCount == 0 || range.layerCount == 0 || range.baseMipLevel >= texture.mipLevels ||
        range.mipLevelCount > texture.mipLevels - range.baseMipLevel ||
        range.baseArrayLayer >= texture.arrayLayers ||
        range.layerCount > texture.arrayLayers - range.baseArrayLayer) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "subresource range exceeds texture", 1));
    }
    if (!TextureFormatSupportsAspect(texture.format, range.aspect)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "aspect is incompatible with texture format", 2));
    }
    TextureViewType viewType = desc.viewType;
    if (viewType == TextureViewType::Default) {
        switch (texture.dimension) {
            case TextureDimension::Dim1D: viewType = TextureViewType::D1; break;
            case TextureDimension::Dim2D:
                if (range.layerCount > 1u) {
                    viewType = TextureViewType::D2Array;
                } else {
                    viewType = TextureViewType::D2;
                }
                break;
            case TextureDimension::Dim3D: viewType = TextureViewType::D3; break;
        }
    }
    if (viewType != TextureViewType::D1 && viewType != TextureViewType::D2 && viewType != TextureViewType::D2Array &&
        viewType != TextureViewType::Cube && viewType != TextureViewType::CubeArray && viewType != TextureViewType::D3) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "unknown texture view type", 3));
    }
    if (viewType == TextureViewType::D1 && texture.dimension != TextureDimension::Dim1D) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "D1 view requires 1D texture", 3));
    }
    if (viewType == TextureViewType::D3 && texture.dimension != TextureDimension::Dim3D) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "D3 view requires 3D texture", 4));
    }
    if ((viewType == TextureViewType::D2 || viewType == TextureViewType::D2Array ||
         viewType == TextureViewType::Cube || viewType == TextureViewType::CubeArray) &&
        texture.dimension != TextureDimension::Dim2D) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "2D view requires 2D texture", 5));
    }
    if (viewType == TextureViewType::Cube) {
        if (range.layerCount != 6u || texture.sampleCount != 1u) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "cube view requires exactly 6 single-sampled layers", 6));
        }
    }
    if (viewType == TextureViewType::CubeArray) {
        if ((range.layerCount % 6u) != 0u || texture.sampleCount != 1u) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "cube array view requires 6-aligned single-sampled layers", 6));
        }
    }
    if (viewType == TextureViewType::D2Array && range.layerCount <= 1u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.TextureViewDesc", "2D array view requires layerCount > 1", 7));
    }
    NormalizedTextureViewDesc normalized;
    normalized.viewType = viewType;
    normalized.range = range;
    out = normalized;
    return Result<void>::Success();
}

u64 HashTextureViewDesc(const NormalizedTextureViewDesc& desc) noexcept {
    u64 fields[4] = {static_cast<u64>(desc.viewType),
                     (static_cast<u64>(desc.range.aspect) << 32) | static_cast<u64>(desc.range.baseMipLevel),
                     (static_cast<u64>(desc.range.mipLevelCount) << 32) | static_cast<u64>(desc.range.baseArrayLayer),
                     static_cast<u64>(desc.range.layerCount)};
    return Hash64(fields, sizeof(fields), 0x52544856u);
}

Result<void> NormalizeSamplerDesc(const SamplerDesc& desc, NormalizedSamplerDesc& out) noexcept {
    const u8 minF = static_cast<u8>(desc.minFilter);
    const u8 magF = static_cast<u8>(desc.magFilter);
    const u8 mipF = static_cast<u8>(desc.mipmapFilter);
    if (minF > static_cast<u8>(FilterMode::Linear) || magF > static_cast<u8>(FilterMode::Linear) ||
        mipF > static_cast<u8>(FilterMode::Linear)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.SamplerDesc", "unsupported filter mode", 1));
    }
    const u8 addrU = static_cast<u8>(desc.addressU);
    const u8 addrV = static_cast<u8>(desc.addressV);
    const u8 addrW = static_cast<u8>(desc.addressW);
    if (addrU > static_cast<u8>(AddressMode::MirrorRepeat) ||
        addrV > static_cast<u8>(AddressMode::MirrorRepeat) ||
        addrW > static_cast<u8>(AddressMode::MirrorRepeat)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.SamplerDesc", "unsupported address mode", 2));
    }
    if (static_cast<u8>(desc.compare) > static_cast<u8>(CompareOp::Always)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.SamplerDesc", "unsupported compare operation", 3));
    }
    if (!IsFiniteFloat(desc.mipLodBias) || desc.mipLodBias < -16.0f || desc.mipLodBias > 16.0f) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.SamplerDesc", "mipLodBias out of range", 4));
    }
    if (!IsFiniteFloat(desc.maxAnisotropy) || desc.maxAnisotropy < 1.0f || desc.maxAnisotropy > 16.0f) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.SamplerDesc", "maxAnisotropy out of range", 5));
    }
    const u32 anisotropy = static_cast<u32>(desc.maxAnisotropy);
    if (static_cast<float>(anisotropy) != desc.maxAnisotropy || !IsPowerOfTwoU32(anisotropy)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.SamplerDesc", "maxAnisotropy must be power-of-two 1..16", 6));
    }
    if (anisotropy > 1u && (desc.minFilter != FilterMode::Linear || desc.magFilter != FilterMode::Linear ||
                            desc.mipmapFilter != FilterMode::Linear)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.SamplerDesc", "anisotropy requires linear filtering", 7));
    }
    if (desc.compareEnabled && (desc.minFilter != FilterMode::Nearest || desc.magFilter != FilterMode::Nearest ||
                                desc.mipmapFilter != FilterMode::Nearest)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::UnsupportedPlatform, "RHI.SamplerDesc", "comparison sampler requires nearest filtering", 8));
    }
    NormalizedSamplerDesc normalized;
    normalized.minFilter = desc.minFilter;
    normalized.magFilter = desc.magFilter;
    normalized.mipmapFilter = desc.mipmapFilter;
    normalized.addressU = desc.addressU;
    normalized.addressV = desc.addressV;
    normalized.addressW = desc.addressW;
    normalized.mipLodBias = desc.mipLodBias;
    normalized.maxAnisotropy = desc.maxAnisotropy;
    normalized.compareEnabled = desc.compareEnabled;
    normalized.compare = desc.compare;
    out = normalized;
    return Result<void>::Success();
}

u64 HashSamplerDesc(const NormalizedSamplerDesc& desc) noexcept {
    u64 bits[3] = {static_cast<u64>(static_cast<u16>(desc.minFilter)) |
                           (static_cast<u64>(static_cast<u16>(desc.magFilter)) << 16) |
                           (static_cast<u64>(static_cast<u16>(desc.mipmapFilter)) << 32) |
                           (static_cast<u64>(static_cast<u16>(desc.addressU)) << 48),
                   static_cast<u64>(static_cast<u16>(desc.addressV)) |
                           (static_cast<u64>(static_cast<u16>(desc.addressW)) << 16) |
                           (static_cast<u64>(static_cast<u16>(desc.compare)) << 32) |
                           (static_cast<u64>(desc.compareEnabled ? 1u : 0u) << 48),
                   Hash64(&desc.mipLodBias, sizeof(float), 0x534D504cu) ^
                           Hash64(&desc.maxAnisotropy, sizeof(float), 0x534D504du)};
    return Hash64(bits, sizeof(bits), 0x53414D50u);
}

bool SamplerDescEqual(const NormalizedSamplerDesc& a, const NormalizedSamplerDesc& b) noexcept {
    return a.minFilter == b.minFilter && a.magFilter == b.magFilter && a.mipmapFilter == b.mipmapFilter &&
           a.addressU == b.addressU && a.addressV == b.addressV && a.addressW == b.addressW &&
           a.mipLodBias == b.mipLodBias && a.maxAnisotropy == b.maxAnisotropy &&
           a.compareEnabled == b.compareEnabled && a.compare == b.compare;
}

Result<void> NormalizeShaderModuleDesc(const ShaderModuleDesc& desc, AllocatorContext allocator,
                                       NormalizedShaderModuleDesc& out) noexcept {
    if (desc.stage != ShaderStage::Vertex && desc.stage != ShaderStage::Fragment && desc.stage != ShaderStage::Compute) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ShaderModuleDesc", "invalid shader stage", 1));
    }
    if (desc.entryPoint.IsEmpty() || desc.source.IsEmpty()) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.ShaderModuleDesc", "entry point and source must be non-empty", 2));
    }
    NormalizedShaderModuleDesc normalized;
    normalized.stage = desc.stage;
    normalized.entryPoint = String(allocator);
    normalized.source = String(allocator);
    if (!normalized.entryPoint.TryAssign(desc.entryPoint) || !normalized.source.TryAssign(desc.source)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.ShaderModuleDesc", "failed to copy shader source", 3));
    }
    out = std::move(normalized);
    return Result<void>::Success();
}

} // namespace nova::rhi
