#pragma once

#include "device/rhi_types.hpp"

namespace nova::rhi {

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

} // namespace nova::rhi
