#include "resources/format.hpp"

namespace nova::rhi {

namespace {

struct FormatEntry {
    Format format;
    const char* name;
    FormatInfo info;
    FormatCapabilities caps;
};

[[nodiscard]] FormatCapabilities MakeCaps(bool sampled, bool linearFilter, bool renderAttachment, bool blendable,
                                          bool storage, bool copySrc, bool copyDst, bool vertex, u8 msaaMask,
                                          CapabilityStatus status = CapabilityStatus::Supported) noexcept {
    FormatCapabilities caps;
    caps.status = status;
    caps.sampled = sampled;
    caps.linearFilter = linearFilter;
    caps.renderAttachment = renderAttachment;
    caps.blendable = blendable;
    caps.storage = storage;
    caps.copySrc = copySrc;
    caps.copyDst = copyDst;
    caps.vertex = vertex;
    caps.msaaSampleMask = msaaMask;
    return caps;
}

[[nodiscard]] FormatInfo MakeInfo(u8 bw, u8 bh, u8 bytes, bool compressed, bool depth, bool stencil, bool srgb) noexcept {
    FormatInfo info;
    info.blockWidth = bw;
    info.blockHeight = bh;
    info.bytesPerBlock = bytes;
    info.compressed = compressed;
    info.depth = depth;
    info.stencil = stencil;
    info.srgb = srgb;
    info.known = true;
    return info;
}

constexpr u8 kMsaa1 = 0x01u;
constexpr u8 kMsaa1And4 = 0x07u;

[[nodiscard]] const FormatEntry* FindEntry(Format format) noexcept {
    static const FormatEntry kEntries[] = {
            {Format::R8Unorm, "R8Unorm", MakeInfo(1, 1, 1, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::RG8Unorm, "RG8Unorm", MakeInfo(1, 1, 2, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::RGBA8Unorm, "RGBA8Unorm", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, true, true, true, true, true, true, false, kMsaa1And4)},
            {Format::RGBA8Srgb, "RGBA8Srgb", MakeInfo(1, 1, 4, false, false, false, true),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::BGRA8Unorm, "BGRA8Unorm", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::BGRA8Srgb, "BGRA8Srgb", MakeInfo(1, 1, 4, false, false, false, true),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::R16Float, "R16Float", MakeInfo(1, 1, 2, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::RG16Float, "RG16Float", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::RGBA16Float, "RGBA16Float", MakeInfo(1, 1, 8, false, false, false, false),
             MakeCaps(true, true, true, true, true, true, true, false, kMsaa1And4)},
            {Format::R32Float, "R32Float", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, true, false, false, true, true, true, false, kMsaa1)},
            {Format::R32Uint, "R32Uint", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, false, false, false, true, true, true, false, kMsaa1)},
            {Format::RGB10A2Unorm, "RGB10A2Unorm", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::RG11B10Float, "RG11B10Float", MakeInfo(1, 1, 4, false, false, false, false),
             MakeCaps(true, true, true, true, false, true, true, false, kMsaa1And4)},
            {Format::D16Unorm, "D16Unorm", MakeInfo(1, 1, 2, false, true, false, false),
             MakeCaps(true, true, true, false, false, true, true, false, kMsaa1And4)},
            {Format::D24UnormS8Uint, "D24UnormS8Uint", MakeInfo(1, 1, 4, false, true, true, false),
             MakeCaps(true, true, true, false, false, true, true, false, kMsaa1And4)},
            {Format::D32Float, "D32Float", MakeInfo(1, 1, 4, false, true, false, false),
             MakeCaps(true, true, true, false, false, true, true, false, kMsaa1And4)},
            {Format::BC1RGBAUnorm, "BC1RGBAUnorm", MakeInfo(4, 4, 8, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::BC2RGBAUnorm, "BC2RGBAUnorm", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::BC3RGBAUnorm, "BC3RGBAUnorm", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::BC4RUnorm, "BC4RUnorm", MakeInfo(4, 4, 8, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::BC5RGUnorm, "BC5RGUnorm", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::BC6HRGBUfloat, "BC6HRGBUfloat", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::BC7RGBAUnorm, "BC7RGBAUnorm", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::ETC2RGB8Unorm, "ETC2RGB8Unorm", MakeInfo(4, 4, 8, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::ETC2RGBA8Unorm, "ETC2RGBA8Unorm", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
            {Format::ASTC4x4Unorm, "ASTC4x4Unorm", MakeInfo(4, 4, 16, true, false, false, false),
             MakeCaps(true, true, false, false, false, true, true, false, kMsaa1)},
    };
    for (const FormatEntry& entry : kEntries) {
        if (entry.format == format) {
            return &entry;
        }
    }
    return nullptr;
}

} // namespace

const char* FormatName(Format format) noexcept {
    const FormatEntry* entry = FindEntry(format);
    return entry != nullptr ? entry->name : "Undefined";
}

FormatInfo GetFormatInfo(Format format) noexcept {
    const FormatEntry* entry = FindEntry(format);
    return entry != nullptr ? entry->info : FormatInfo{};
}

FormatCapabilities GetFormatCapabilities(Format format, DeviceTier tier) noexcept {
    const FormatEntry* entry = FindEntry(format);
    if (entry == nullptr) {
        FormatCapabilities unknown;
        unknown.status = CapabilityStatus::Unavailable;
        return unknown;
    }
    FormatCapabilities caps = entry->caps;
    if (entry->info.compressed) {
        if ((format == Format::BC1RGBAUnorm || format == Format::BC2RGBAUnorm || format == Format::BC3RGBAUnorm ||
             format == Format::BC4RUnorm || format == Format::BC5RGUnorm || format == Format::BC6HRGBUfloat ||
             format == Format::BC7RGBAUnorm)) {
            if (tier == DeviceTier::Tier0) {
                caps.status = CapabilityStatus::Unavailable;
                caps.sampled = false;
                caps.linearFilter = false;
                caps.copySrc = false;
                caps.copyDst = false;
            }
        } else if ((format == Format::ETC2RGB8Unorm || format == Format::ETC2RGBA8Unorm ||
                    format == Format::ASTC4x4Unorm)) {
            if (tier == DeviceTier::Tier0) {
                caps.status = CapabilityStatus::Unavailable;
                caps.sampled = false;
                caps.linearFilter = false;
                caps.copySrc = false;
                caps.copyDst = false;
            }
        }
    }
    return caps;
}

bool IsKnownFormat(Format format) noexcept { return FindEntry(format) != nullptr; }
bool IsDepthFormat(Format format) noexcept {
    const FormatEntry* entry = FindEntry(format);
    return entry != nullptr && entry->info.depth;
}
bool IsStencilFormat(Format format) noexcept {
    const FormatEntry* entry = FindEntry(format);
    return entry != nullptr && entry->info.stencil;
}
bool IsColorFormat(Format format) noexcept {
    const FormatEntry* entry = FindEntry(format);
    return entry != nullptr && !entry->info.depth && !entry->info.stencil;
}
bool IsCompressedFormat(Format format) noexcept {
    const FormatEntry* entry = FindEntry(format);
    return entry != nullptr && entry->info.compressed;
}

} // namespace nova::rhi
