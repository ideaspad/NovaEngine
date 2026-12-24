#pragma once

#include <stdint.h>
#include <type_traits>

#include "device/rhi_types.hpp"

namespace nova::rhi {

inline constexpr u16 kMinKnownFormatValue = static_cast<u16>(Format::R8Unorm);
inline constexpr u16 kMaxKnownFormatValue = static_cast<u16>(Format::ASTC4x4Unorm);
inline constexpr u32 kKnownFormatCount = static_cast<u32>(kMaxKnownFormatValue);

struct FormatInfo {
    u8 blockWidth = 1;
    u8 blockHeight = 1;
    u8 bytesPerBlock = 0;
    bool compressed = false;
    bool depth = false;
    bool stencil = false;
    bool srgb = false;
    bool known = false;
};

struct ReadbackLayout {
    u32 width = 0;
    u32 height = 0;
    Format format = Format::Undefined;
    u32 tightBytesPerRow = 0;
    u32 alignedBytesPerRow = 0;
    u64 tightTotalBytes = 0;
    u64 alignedTotalBytes = 0;
    u64 alignedPaddedBytes = 0;
    u64 bufferOffset = 0;
    u64 requiredBufferBytes = 0;
    u64 requiredPaddedBufferBytes = 0;
};

[[nodiscard]] constexpr bool IsValidFormatEnum(Format format) noexcept {
    return static_cast<u16>(format) <= kMaxKnownFormatValue;
}

[[nodiscard]] constexpr bool IsKnownFormatEnum(Format format) noexcept {
    const u16 raw = static_cast<u16>(format);
    return raw >= kMinKnownFormatValue && raw <= kMaxKnownFormatValue;
}

[[nodiscard]] constexpr bool IsDepthFormatEnum(Format format) noexcept {
    return format == Format::D16Unorm || format == Format::D24UnormS8Uint || format == Format::D32Float;
}

[[nodiscard]] constexpr bool IsStencilFormatEnum(Format format) noexcept {
    return format == Format::D24UnormS8Uint;
}

[[nodiscard]] constexpr bool IsSrgbFormatEnum(Format format) noexcept {
    return format == Format::RGBA8Srgb || format == Format::BGRA8Srgb;
}

[[nodiscard]] constexpr bool IsCompressedFormatEnum(Format format) noexcept {
    const u16 raw = static_cast<u16>(format);
    return raw >= static_cast<u16>(Format::BC1RGBAUnorm) && raw <= static_cast<u16>(Format::ASTC4x4Unorm);
}

[[nodiscard]] constexpr bool IsColorFormatEnum(Format format) noexcept {
    return IsKnownFormatEnum(format) && !IsDepthFormatEnum(format) && !IsStencilFormatEnum(format);
}

[[nodiscard]] constexpr bool IsValidDeviceTier(DeviceTier tier) noexcept {
    return static_cast<u8>(tier) <= static_cast<u8>(DeviceTier::Tier3);
}

[[nodiscard]] constexpr bool IsValidFormatInfo(const FormatInfo& info) noexcept {
    if (!info.known) {
        return true;
    }
    return info.blockWidth >= 1u && info.blockHeight >= 1u && info.bytesPerBlock > 0u &&
           !(info.compressed && (info.depth || info.stencil));
}

// Overflow-safe block/row/alignment math for texture and readback sizing (CPP_STYLE.md §4).
[[nodiscard]] constexpr bool CheckedBlockCountU64(u32 texels, u8 blockDim, u64& outBlocks) noexcept {
    if (blockDim == 0u) {
        return false;
    }
    if (texels == 0u) {
        outBlocks = 0u;
        return true;
    }
    outBlocks = ((static_cast<u64>(texels) - 1u) / static_cast<u64>(blockDim)) + 1u;
    return true;
}

[[nodiscard]] constexpr bool CheckedAlignUpMultipleU64(u64 value, u64 alignment, u64& outAligned) noexcept {
    if (alignment == 0u) {
        return false;
    }
    const u64 rem = value % alignment;
    if (rem == 0u) {
        outAligned = value;
        return true;
    }
    const u64 pad = alignment - rem;
    if (value > UINT64_MAX - pad) {
        return false;
    }
    outAligned = value + pad;
    return true;
}

[[nodiscard]] constexpr bool CheckedFormatRowBytesU64(u32 width, const FormatInfo& info, u64& outRowBytes) noexcept {
    if (!info.known || !IsValidFormatInfo(info)) {
        return false;
    }
    u64 blocksX = 0u;
    if (!CheckedBlockCountU64(width, info.blockWidth, blocksX)) {
        return false;
    }
    const u64 bpb = static_cast<u64>(info.bytesPerBlock);
    if (blocksX > UINT64_MAX / bpb) {
        return false;
    }
    outRowBytes = blocksX * bpb;
    return true;
}

[[nodiscard]] constexpr bool CheckedFormatImageBytesU64(u32 width, u32 height, const FormatInfo& info, u32 sampleCount,
                                                        u64& outBytes) noexcept {
    if (sampleCount == 0u || !info.known || !IsValidFormatInfo(info)) {
        return false;
    }
    u64 blocksX = 0u;
    u64 blocksY = 0u;
    if (!CheckedBlockCountU64(width, info.blockWidth, blocksX) ||
        !CheckedBlockCountU64(height, info.blockHeight, blocksY)) {
        return false;
    }
    if (blocksX != 0u && blocksY > UINT64_MAX / blocksX) {
        return false;
    }
    const u64 totalBlocks = blocksX * blocksY;
    const u64 bpb = static_cast<u64>(info.bytesPerBlock);
    if (totalBlocks > UINT64_MAX / bpb) {
        return false;
    }
    const u64 singleSample = totalBlocks * bpb;
    const u64 samples = static_cast<u64>(sampleCount);
    if (singleSample > UINT64_MAX / samples) {
        return false;
    }
    outBytes = singleSample * samples;
    return true;
}

[[nodiscard]] constexpr bool IsValidReadbackLayout(const ReadbackLayout& layout) noexcept {
    if (layout.width == 0u || layout.height == 0u || !IsKnownFormatEnum(layout.format)) {
        return false;
    }
    if (layout.tightBytesPerRow == 0u || layout.alignedBytesPerRow < layout.tightBytesPerRow) {
        return false;
    }
    if (layout.tightTotalBytes == 0u || layout.alignedTotalBytes < layout.tightTotalBytes ||
        layout.alignedPaddedBytes < layout.alignedTotalBytes) {
        return false;
    }
    if (layout.bufferOffset > UINT64_MAX - layout.alignedTotalBytes ||
        layout.bufferOffset > UINT64_MAX - layout.alignedPaddedBytes) {
        return false;
    }
    return layout.requiredBufferBytes == layout.bufferOffset + layout.alignedTotalBytes &&
           layout.requiredPaddedBufferBytes == layout.bufferOffset + layout.alignedPaddedBytes;
}

[[nodiscard]] const char* FormatName(Format format) noexcept;
[[nodiscard]] FormatInfo GetFormatInfo(Format format) noexcept;
[[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format, DeviceTier tier = DeviceTier::Tier1) noexcept;
[[nodiscard]] Result<void> ComputeReadbackLayout(u32 width, u32 height, Format format, u32 rowAlignment,
                                                 u32 offsetAlignment, u64 requestedOffset,
                                                 ReadbackLayout& outLayout) noexcept;
[[nodiscard]] bool IsKnownFormat(Format format) noexcept;
[[nodiscard]] bool IsDepthFormat(Format format) noexcept;
[[nodiscard]] bool IsStencilFormat(Format format) noexcept;
[[nodiscard]] bool IsColorFormat(Format format) noexcept;
[[nodiscard]] bool IsCompressedFormat(Format format) noexcept;

// ABI / layout and constexpr helper invariants.
static_assert(sizeof(Format) == sizeof(u16), "Format enum must remain 16-bit");
static_assert(std::is_same_v<std::underlying_type_t<Format>, u16>, "Format underlying type must be u16");
static_assert(kMinKnownFormatValue == 1u && kMaxKnownFormatValue == 26u, "Format enum range mismatch");
static_assert(std::is_trivially_copyable_v<FormatInfo> && std::is_standard_layout_v<FormatInfo>,
              "FormatInfo must remain trivially copyable and standard layout");
static_assert(sizeof(FormatInfo) == 8u && alignof(FormatInfo) == 1u, "FormatInfo ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<ReadbackLayout> && std::is_standard_layout_v<ReadbackLayout>,
              "ReadbackLayout must remain trivially copyable and standard layout");
static_assert(sizeof(ReadbackLayout) == 72u && alignof(ReadbackLayout) == 8u, "ReadbackLayout ABI layout mismatch");

static_assert(IsValidFormatEnum(Format::Undefined) && !IsKnownFormatEnum(Format::Undefined));
static_assert(IsKnownFormatEnum(Format::R8Unorm) && IsKnownFormatEnum(Format::ASTC4x4Unorm));
static_assert(!IsValidFormatEnum(static_cast<Format>(kMaxKnownFormatValue + 1u)));
static_assert(IsDepthFormatEnum(Format::D24UnormS8Uint) && IsStencilFormatEnum(Format::D24UnormS8Uint));
static_assert(IsDepthFormatEnum(Format::D32Float) && !IsStencilFormatEnum(Format::D32Float));
static_assert(IsColorFormatEnum(Format::RGBA8Unorm) && IsSrgbFormatEnum(Format::RGBA8Srgb));
static_assert(IsCompressedFormatEnum(Format::BC1RGBAUnorm) && IsCompressedFormatEnum(Format::ASTC4x4Unorm));
static_assert(!IsCompressedFormatEnum(Format::D32Float));
static_assert(IsValidDeviceTier(DeviceTier::Tier0) && IsValidDeviceTier(DeviceTier::Tier3));
static_assert(!IsValidDeviceTier(static_cast<DeviceTier>(4u)));

} // namespace nova::rhi
