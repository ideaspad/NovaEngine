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

[[nodiscard]] const char* FormatName(Format format) noexcept;
[[nodiscard]] FormatInfo GetFormatInfo(Format format) noexcept;
[[nodiscard]] FormatCapabilities GetFormatCapabilities(Format format, DeviceTier tier = DeviceTier::Tier1) noexcept;
[[nodiscard]] bool IsKnownFormat(Format format) noexcept;
[[nodiscard]] bool IsDepthFormat(Format format) noexcept;
[[nodiscard]] bool IsStencilFormat(Format format) noexcept;
[[nodiscard]] bool IsColorFormat(Format format) noexcept;
[[nodiscard]] bool IsCompressedFormat(Format format) noexcept;

} // namespace nova::rhi
