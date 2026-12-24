#include "resources/format.hpp"

namespace nova::rhi {

namespace {

struct PackedFormatEntry {
    u8 bytesPerBlock;
    u8 infoFlags;
    u16 capsFlags;
};
static_assert(sizeof(PackedFormatEntry) == 4u, "PackedFormatEntry must remain 4 bytes");

constexpr u8 kInfoCompressed = 1u << 0;
constexpr u8 kInfoDepth = 1u << 1;
constexpr u8 kInfoStencil = 1u << 2;
constexpr u8 kInfoSrgb = 1u << 3;
constexpr u8 kInfoBlock4x4 = 1u << 4;

constexpr u16 kCapSampled = 1u << 0;
constexpr u16 kCapLinearFilter = 1u << 1;
constexpr u16 kCapRenderAttachment = 1u << 2;
constexpr u16 kCapBlendable = 1u << 3;
constexpr u16 kCapStorage = 1u << 4;
constexpr u16 kCapCopySrc = 1u << 5;
constexpr u16 kCapCopyDst = 1u << 6;
constexpr u16 kCapVertex = 1u << 7;
constexpr u16 kCapMsaaShift = 8u;

[[nodiscard]] constexpr PackedFormatEntry MakeEntry(u8 blockDim, u8 bytes, bool compressed, bool depth, bool stencil,
                                                    bool srgb, bool sampled, bool linearFilter, bool renderAttachment,
                                                    bool blendable, bool storage, bool copySrc, bool copyDst,
                                                    bool vertex, u8 msaaMask) noexcept {
    const u8 iFlags = static_cast<u8>((compressed ? kInfoCompressed : 0u) | (depth ? kInfoDepth : 0u) |
                                      (stencil ? kInfoStencil : 0u) | (srgb ? kInfoSrgb : 0u) |
                                      (blockDim == 4u ? kInfoBlock4x4 : 0u));
    const u16 cFlags = static_cast<u16>((sampled ? kCapSampled : 0u) | (linearFilter ? kCapLinearFilter : 0u) |
                                        (renderAttachment ? kCapRenderAttachment : 0u) |
                                        (blendable ? kCapBlendable : 0u) | (storage ? kCapStorage : 0u) |
                                        (copySrc ? kCapCopySrc : 0u) | (copyDst ? kCapCopyDst : 0u) |
                                        (vertex ? kCapVertex : 0u) | (static_cast<u16>(msaaMask) << kCapMsaaShift));
    return PackedFormatEntry{bytes, iFlags, cFlags};
}

constexpr u8 kMsaa1 = 0x01u;
constexpr u8 kMsaa1And4 = 0x07u;

constexpr PackedFormatEntry kEntries[] = {
        MakeEntry(1, 1, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // R8Unorm
        MakeEntry(1, 2, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // RG8Unorm
        MakeEntry(1, 4, false, false, false, false, true, true, true, true, true, true, true, false, kMsaa1And4),    // RGBA8Unorm
        MakeEntry(1, 4, false, false, false, true, true, true, true, true, false, true, true, false, kMsaa1And4),    // RGBA8Srgb
        MakeEntry(1, 4, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // BGRA8Unorm
        MakeEntry(1, 4, false, false, false, true, true, true, true, true, false, true, true, false, kMsaa1And4),    // BGRA8Srgb
        MakeEntry(1, 2, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // R16Float
        MakeEntry(1, 4, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // RG16Float
        MakeEntry(1, 8, false, false, false, false, true, true, true, true, true, true, true, false, kMsaa1And4),    // RGBA16Float
        MakeEntry(1, 4, false, false, false, false, true, true, false, false, true, true, true, false, kMsaa1),      // R32Float
        MakeEntry(1, 4, false, false, false, false, true, false, false, false, true, true, true, false, kMsaa1),     // R32Uint
        MakeEntry(1, 4, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // RGB10A2Unorm
        MakeEntry(1, 4, false, false, false, false, true, true, true, true, false, true, true, false, kMsaa1And4),   // RG11B10Float
        MakeEntry(1, 2, false, true, false, false, true, true, true, false, false, true, true, false, kMsaa1And4),   // D16Unorm
        MakeEntry(1, 4, false, true, true, false, true, true, true, false, false, true, true, false, kMsaa1And4),    // D24UnormS8Uint
        MakeEntry(1, 4, false, true, false, false, true, true, true, false, false, true, true, false, kMsaa1And4),   // D32Float
        MakeEntry(4, 8, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),      // BC1RGBAUnorm
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // BC2RGBAUnorm
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // BC3RGBAUnorm
        MakeEntry(4, 8, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),      // BC4RUnorm
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // BC5RGUnorm
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // BC6HRGBUfloat
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // BC7RGBAUnorm
        MakeEntry(4, 8, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),      // ETC2RGB8Unorm
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // ETC2RGBA8Unorm
        MakeEntry(4, 16, true, false, false, false, true, true, false, false, false, true, true, false, kMsaa1),     // ASTC4x4Unorm
};
static_assert(static_cast<u16>(Format::R8Unorm) == 1u, "Format table assumes R8Unorm == 1");
static_assert(sizeof(kEntries) / sizeof(kEntries[0]) == static_cast<size_t>(Format::ASTC4x4Unorm),
              "Format table size must match Format enum count");

// Kept separate from kEntries so LTO dead-strips all format name strings when FormatName() is unused.
constexpr const char* const kFormatNames[] = {
        "R8Unorm",      "RG8Unorm",      "RGBA8Unorm",    "RGBA8Srgb",     "BGRA8Unorm",    "BGRA8Srgb",
        "R16Float",     "RG16Float",     "RGBA16Float",   "R32Float",      "R32Uint",       "RGB10A2Unorm",
        "RG11B10Float", "D16Unorm",      "D24UnormS8Uint","D32Float",      "BC1RGBAUnorm",  "BC2RGBAUnorm",
        "BC3RGBAUnorm", "BC4RUnorm",     "BC5RGUnorm",    "BC6HRGBUfloat", "BC7RGBAUnorm",  "ETC2RGB8Unorm",
        "ETC2RGBA8Unorm","ASTC4x4Unorm",
};
static_assert(sizeof(kFormatNames) / sizeof(kFormatNames[0]) == sizeof(kEntries) / sizeof(kEntries[0]),
              "Format name table size must match kEntries");

[[nodiscard]] const PackedFormatEntry* FindEntry(Format format) noexcept {
    const u16 idx = static_cast<u16>(format);
    if (idx < 1u || idx > static_cast<u16>(sizeof(kEntries) / sizeof(kEntries[0]))) {
        return nullptr;
    }
    return &kEntries[idx - 1u];
}

} // namespace

const char* FormatName(Format format) noexcept {
    const u16 idx = static_cast<u16>(format);
    if (idx < 1u || idx > static_cast<u16>(sizeof(kFormatNames) / sizeof(kFormatNames[0]))) {
        return "Undefined";
    }
    return kFormatNames[idx - 1u];
}

FormatInfo GetFormatInfo(Format format) noexcept {
    const PackedFormatEntry* entry = FindEntry(format);
    if (entry == nullptr) {
        return FormatInfo{};
    }
    const u8 dim = (entry->infoFlags & kInfoBlock4x4) != 0u ? 4u : 1u;
    FormatInfo info{};
    info.blockWidth = dim;
    info.blockHeight = dim;
    info.bytesPerBlock = entry->bytesPerBlock;
    info.compressed = (entry->infoFlags & kInfoCompressed) != 0u;
    info.depth = (entry->infoFlags & kInfoDepth) != 0u;
    info.stencil = (entry->infoFlags & kInfoStencil) != 0u;
    info.srgb = (entry->infoFlags & kInfoSrgb) != 0u;
    info.known = true;
    return info;
}

FormatCapabilities GetFormatCapabilities(Format format, DeviceTier tier) noexcept {
    const PackedFormatEntry* entry = FindEntry(format);
    if (entry == nullptr || static_cast<u8>(tier) > static_cast<u8>(DeviceTier::Tier3)) {
        FormatCapabilities unknown;
        unknown.status = CapabilityStatus::Unavailable;
        return unknown;
    }
    const u16 c = entry->capsFlags;
    FormatCapabilities caps{};
    caps.status = CapabilityStatus::Supported;
    caps.sampled = (c & kCapSampled) != 0u;
    caps.linearFilter = (c & kCapLinearFilter) != 0u;
    caps.renderAttachment = (c & kCapRenderAttachment) != 0u;
    caps.blendable = (c & kCapBlendable) != 0u;
    caps.storage = (c & kCapStorage) != 0u;
    caps.copySrc = (c & kCapCopySrc) != 0u;
    caps.copyDst = (c & kCapCopyDst) != 0u;
    caps.vertex = (c & kCapVertex) != 0u;
    caps.msaaSampleMask = static_cast<u8>((c >> kCapMsaaShift) & 0xFFu);
    if (tier == DeviceTier::Tier0) {
        caps.storage = false;
        if (format == Format::R32Float) {
            caps.linearFilter = false;
        }
        if ((entry->infoFlags & kInfoCompressed) != 0u) {
            caps.status = CapabilityStatus::Unavailable;
            caps.sampled = false;
            caps.linearFilter = false;
            caps.copySrc = false;
            caps.copyDst = false;
        }
    }
    return caps;
}

Result<void> ComputeReadbackLayout(u32 width, u32 height, Format format, u32 rowAlignment, u32 offsetAlignment,
                                   u64 requestedOffset, ReadbackLayout& outLayout) noexcept {
    outLayout = ReadbackLayout{};
    if (width == 0u || height == 0u || rowAlignment == 0u || offsetAlignment == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Readback", "readback dimensions and alignments must be nonzero", 0));
    }
    const FormatInfo info = GetFormatInfo(format);
    if (!info.known || info.blockWidth == 0u || info.blockHeight == 0u || info.bytesPerBlock == 0u) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::InvalidArgument, "RHI.Readback", "unknown readback format", 0));
    }
    const u64 blocksX = (static_cast<u64>(width) + info.blockWidth - 1u) / info.blockWidth;
    const u64 blocksY = (static_cast<u64>(height) + info.blockHeight - 1u) / info.blockHeight;
    if (blocksX > static_cast<u64>(UINT32_MAX) / info.bytesPerBlock) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Readback", "tight row bytes overflow", 0));
    }
    const u64 tightRow = blocksX * info.bytesPerBlock;
    const u64 rowAlign64 = static_cast<u64>(rowAlignment);
    const u64 rowRem = tightRow % rowAlign64;
    u64 alignedRow = tightRow;
    if (rowRem != 0u) {
        const u64 rowPad = rowAlign64 - rowRem;
        if (tightRow > static_cast<u64>(UINT32_MAX) - rowPad) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Readback", "aligned row bytes overflow", 0));
        }
        alignedRow = tightRow + rowPad;
    }
    if (alignedRow > static_cast<u64>(UINT32_MAX)) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Readback", "aligned row bytes exceed u32", 0));
    }
    if (blocksY > UINT64_MAX / tightRow || blocksY > UINT64_MAX / alignedRow) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Readback", "readback total bytes overflow", 0));
    }
    const u64 tightTotal = blocksY * tightRow;
    const u64 alignedPadded = blocksY * alignedRow;
    const u64 alignedTotal = blocksY == 1u ? tightRow : ((blocksY - 1u) * alignedRow + tightRow);
    const u64 offAlign64 = static_cast<u64>(offsetAlignment);
    const u64 offRem = requestedOffset % offAlign64;
    u64 alignedOffset = requestedOffset;
    if (offRem != 0u) {
        const u64 offPad = offAlign64 - offRem;
        if (requestedOffset > UINT64_MAX - offPad) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Readback", "readback buffer offset overflow", 0));
        }
        alignedOffset = requestedOffset + offPad;
    }
    if (alignedTotal > UINT64_MAX - alignedOffset || alignedPadded > UINT64_MAX - alignedOffset) {
        return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(ErrorCode::SizeOverflow, "RHI.Readback", "readback required buffer bytes overflow", 0));
    }
    outLayout.width = width;
    outLayout.height = height;
    outLayout.format = format;
    outLayout.tightBytesPerRow = static_cast<u32>(tightRow);
    outLayout.alignedBytesPerRow = static_cast<u32>(alignedRow);
    outLayout.tightTotalBytes = tightTotal;
    outLayout.alignedTotalBytes = alignedTotal;
    outLayout.alignedPaddedBytes = alignedPadded;
    outLayout.bufferOffset = alignedOffset;
    outLayout.requiredBufferBytes = alignedOffset + alignedTotal;
    outLayout.requiredPaddedBufferBytes = alignedOffset + alignedPadded;
    return Result<void>::Success();
}

bool IsKnownFormat(Format format) noexcept { return FindEntry(format) != nullptr; }
bool IsDepthFormat(Format format) noexcept {
    const PackedFormatEntry* entry = FindEntry(format);
    return entry != nullptr && (entry->infoFlags & kInfoDepth) != 0u;
}
bool IsStencilFormat(Format format) noexcept {
    const PackedFormatEntry* entry = FindEntry(format);
    return entry != nullptr && (entry->infoFlags & kInfoStencil) != 0u;
}
bool IsColorFormat(Format format) noexcept {
    const PackedFormatEntry* entry = FindEntry(format);
    return entry != nullptr && (entry->infoFlags & (kInfoDepth | kInfoStencil)) == 0u;
}
bool IsCompressedFormat(Format format) noexcept {
    const PackedFormatEntry* entry = FindEntry(format);
    return entry != nullptr && (entry->infoFlags & kInfoCompressed) != 0u;
}

} // namespace nova::rhi
