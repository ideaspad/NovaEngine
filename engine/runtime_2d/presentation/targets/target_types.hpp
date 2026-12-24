#pragma once

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::presentation::targets {

// Pixel/attachment formats for RenderTexture logical descriptors (target-backends.md §2).
enum class TargetFormat : uint8_t {
    Undefined = 0,
    RGBA8Unorm = 1,
    RGBA8Srgb = 2,
    D24UnormS8Uint = 3,
    D32Float = 4,
    S8Uint = 5,
};
static_assert(sizeof(TargetFormat) == 1u);

[[nodiscard]] constexpr bool IsValidTargetFormat(TargetFormat format) noexcept {
    return static_cast<uint8_t>(format) <= static_cast<uint8_t>(TargetFormat::S8Uint);
}

[[nodiscard]] constexpr bool IsColorTargetFormat(TargetFormat format) noexcept {
    return format == TargetFormat::RGBA8Unorm || format == TargetFormat::RGBA8Srgb;
}

[[nodiscard]] constexpr bool IsDepthStencilFormat(TargetFormat format) noexcept {
    return format == TargetFormat::D24UnormS8Uint || format == TargetFormat::D32Float ||
           format == TargetFormat::S8Uint;
}

enum class TargetColorEncoding : uint8_t {
    Linear = 0,
    Srgb = 1,
};
static_assert(sizeof(TargetColorEncoding) == 1u);

[[nodiscard]] constexpr bool IsValidTargetColorEncoding(TargetColorEncoding enc) noexcept {
    return enc == TargetColorEncoding::Linear || enc == TargetColorEncoding::Srgb;
}

enum class TargetAlphaMode : uint8_t {
    Premultiplied = 0,
    Straight = 1,
};
static_assert(sizeof(TargetAlphaMode) == 1u);

[[nodiscard]] constexpr bool IsValidTargetAlphaMode(TargetAlphaMode mode) noexcept {
    return mode == TargetAlphaMode::Premultiplied || mode == TargetAlphaMode::Straight;
}

enum class TargetRetentionPolicy : uint8_t {
    Transient = 0,
    Persistent = 1,
    HistoryDoubleBuffered = 2,
};
static_assert(sizeof(TargetRetentionPolicy) == 1u);

[[nodiscard]] constexpr bool IsValidTargetRetentionPolicy(TargetRetentionPolicy policy) noexcept {
    return policy == TargetRetentionPolicy::Transient || policy == TargetRetentionPolicy::Persistent ||
           policy == TargetRetentionPolicy::HistoryDoubleBuffered;
}

// Explicit usage bitmask (target-backends.md §1, §2).
// Never implicitly inject CopySrc, CopyDst, or Sampled.
enum class TargetUsageFlags : uint32_t {
    None = 0u,
    ColorAttachment = 1u << 0,
    DepthStencilAttachment = 1u << 1,
    Sampled = 1u << 2,
    CopySrc = 1u << 3,
    CopyDst = 1u << 4,
};
static_assert(sizeof(TargetUsageFlags) == 4u);

inline constexpr uint32_t kValidTargetUsageMask = static_cast<uint32_t>(TargetUsageFlags::ColorAttachment) |
                                                  static_cast<uint32_t>(TargetUsageFlags::DepthStencilAttachment) |
                                                  static_cast<uint32_t>(TargetUsageFlags::Sampled) |
                                                  static_cast<uint32_t>(TargetUsageFlags::CopySrc) |
                                                  static_cast<uint32_t>(TargetUsageFlags::CopyDst);
static_assert(kValidTargetUsageMask == 0x1Fu);

[[nodiscard]] constexpr bool IsValidTargetUsageFlags(TargetUsageFlags usage) noexcept {
    return (static_cast<uint32_t>(usage) & ~kValidTargetUsageMask) == 0u;
}

[[nodiscard]] constexpr TargetUsageFlags operator|(TargetUsageFlags a, TargetUsageFlags b) noexcept {
    return static_cast<TargetUsageFlags>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}
[[nodiscard]] constexpr TargetUsageFlags operator&(TargetUsageFlags a, TargetUsageFlags b) noexcept {
    return static_cast<TargetUsageFlags>(static_cast<uint32_t>(a) & static_cast<uint32_t>(b));
}
[[nodiscard]] constexpr bool HasUsage(TargetUsageFlags set, TargetUsageFlags flag) noexcept {
    return (static_cast<uint32_t>(set) & static_cast<uint32_t>(flag)) != 0u;
}

enum class SubresourceAspect : uint8_t {
    None = 0u,
    Color = 1u << 0,
    Depth = 1u << 1,
    Stencil = 1u << 2,
};
static_assert(sizeof(SubresourceAspect) == 1u);

inline constexpr uint8_t kValidSubresourceAspectMask = static_cast<uint8_t>(SubresourceAspect::Color) |
                                                       static_cast<uint8_t>(SubresourceAspect::Depth) |
                                                       static_cast<uint8_t>(SubresourceAspect::Stencil);
static_assert(kValidSubresourceAspectMask == 0x07u);

[[nodiscard]] constexpr bool IsValidSubresourceAspect(SubresourceAspect aspects) noexcept {
    return (static_cast<uint8_t>(aspects) & ~kValidSubresourceAspectMask) == 0u;
}

[[nodiscard]] constexpr SubresourceAspect operator|(SubresourceAspect a, SubresourceAspect b) noexcept {
    return static_cast<SubresourceAspect>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}
[[nodiscard]] constexpr SubresourceAspect operator&(SubresourceAspect a, SubresourceAspect b) noexcept {
    return static_cast<SubresourceAspect>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}
[[nodiscard]] constexpr bool HasAspect(SubresourceAspect set, SubresourceAspect flag) noexcept {
    return (static_cast<uint8_t>(set) & static_cast<uint8_t>(flag)) != 0u;
}

// Half-open subresource range for alias/feedback checking (target-backends.md §3).
struct SubresourceRange {
    uint32_t baseMip = 0u;
    uint32_t mipCount = 1u;
    uint32_t baseLayer = 0u;
    uint32_t layerCount = 1u;
    SubresourceAspect aspects = SubresourceAspect::Color;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return mipCount > 0u && layerCount > 0u && aspects != SubresourceAspect::None &&
               IsValidSubresourceAspect(aspects) && baseMip <= (UINT32_MAX - mipCount) &&
               baseLayer <= (UINT32_MAX - layerCount);
    }

    [[nodiscard]] constexpr bool Overlaps(const SubresourceRange& other) const noexcept {
        if (!IsValid() || !other.IsValid()) {
            return false;
        }
        if ((aspects & other.aspects) == SubresourceAspect::None) {
            return false;
        }
        const uint32_t mipEndA = baseMip + mipCount;
        const uint32_t mipEndB = other.baseMip + other.mipCount;
        const uint32_t layerEndA = baseLayer + layerCount;
        const uint32_t layerEndB = other.baseLayer + other.layerCount;
        return baseMip < mipEndB && other.baseMip < mipEndA && baseLayer < layerEndB && other.baseLayer < layerEndA;
    }

    [[nodiscard]] constexpr bool operator==(const SubresourceRange& other) const noexcept {
        return baseMip == other.baseMip && mipCount == other.mipCount && baseLayer == other.baseLayer &&
               layerCount == other.layerCount && aspects == other.aspects;
    }
    [[nodiscard]] constexpr bool operator!=(const SubresourceRange& other) const noexcept { return !(*this == other); }
};

// Half-open 2D pixel region [x, x+width) x [y, y+height), top-left origin.
struct PixelSubRect {
    uint32_t x = 0u;
    uint32_t y = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;

    [[nodiscard]] constexpr bool IsEmpty() const noexcept { return width == 0u || height == 0u; }

    // Overflow-safe bounds check (target-backends.md §2.1): x <= W && w <= W - x.
    [[nodiscard]] constexpr bool IsContainedIn(uint32_t texWidth, uint32_t texHeight) const noexcept {
        if (IsEmpty()) {
            return false;
        }
        if (x > texWidth || width > (texWidth - x)) {
            return false;
        }
        if (y > texHeight || height > (texHeight - y)) {
            return false;
        }
        return true;
    }
};

// Project-level persistent RenderTexture descriptor (camera-target.md §4).
struct RenderTextureDesc {
    uint64_t stableResourceKey = 0u;
    uint32_t width = 0u;
    uint32_t height = 0u;
    TargetFormat colorFormat = TargetFormat::RGBA8Unorm;
    TargetColorEncoding colorEncoding = TargetColorEncoding::Linear;
    TargetAlphaMode alphaMode = TargetAlphaMode::Premultiplied;
    uint32_t sampleCount = 1u;
    uint32_t arrayLayers = 1u;
    uint32_t mipLevels = 1u;
    bool hasDepthStencil = false;
    TargetFormat depthStencilFormat = TargetFormat::D24UnormS8Uint;
    TargetUsageFlags usage = TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled;
    TargetRetentionPolicy retention = TargetRetentionPolicy::Persistent;
    float clearColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    uint8_t capacityTier = 1u;

    [[nodiscard]] constexpr bool MatchesPhysicalLayout(const RenderTextureDesc& other) const noexcept {
        return width == other.width && height == other.height && colorFormat == other.colorFormat &&
               colorEncoding == other.colorEncoding && sampleCount == other.sampleCount &&
               arrayLayers == other.arrayLayers && mipLevels == other.mipLevels &&
               hasDepthStencil == other.hasDepthStencil &&
               (!hasDepthStencil || depthStencilFormat == other.depthStencilFormat) && usage == other.usage;
    }
};

// Device capability intersection inputs (target-backends.md §2.3).
struct TargetDeviceCapabilities {
    uint32_t maxTextureDimension2D = 4096u;
    uint32_t sampleCountMask = 1u; // Bitmask: 1, 2, 4, 8
    bool supportsRgba8RenderAttachment = true;
    bool supportsRgba8Blendable = true;
    bool supportsRgba8Sampled = true;
    bool supportsRgba8LinearFilter = true;
    bool supportsRgba8CopySrc = true;
    bool supportsRgba8CopyDst = true;
    bool supportsDepthStencil = true;
    bool supportsAsyncReadback = true;
    uint32_t readbackRowAlignmentBytes = 256u;
    uint32_t readbackOffsetAlignmentBytes = 1u;
    uint64_t maxSingleAllocationBytes = UINT64_C(64) * 1024u * 1024u;
};

// World-scoped generation-checked logical target handle (camera-target.md §4).
struct LogicalTargetHandle {
    uint64_t worldKey = 0u;
    uint32_t slot = 0u;
    uint32_t generation = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return worldKey != 0u && slot != 0u && generation != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const LogicalTargetHandle& other) const noexcept {
        return worldKey == other.worldKey && slot == other.slot && generation == other.generation;
    }
    [[nodiscard]] constexpr bool operator!=(const LogicalTargetHandle& other) const noexcept {
        return !(*this == other);
    }
};

// Epoch- and queue-scoped GPU submission fence token (target-backends.md §6, §7).
// Never compare token values across different deviceEpoch or queueId.
struct SubmissionFenceToken {
    uint32_t deviceEpoch = 0u;
    uint32_t queueId = 0u;
    uint64_t value = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return deviceEpoch != 0u && value != 0u; }
    [[nodiscard]] constexpr bool operator==(const SubmissionFenceToken& other) const noexcept {
        return deviceEpoch == other.deviceEpoch && queueId == other.queueId && value == other.value;
    }
    [[nodiscard]] constexpr bool operator!=(const SubmissionFenceToken& other) const noexcept {
        return !(*this == other);
    }
};

// Opaque physical allocation identity (never exposed as a raw GPU pointer).
struct PhysicalAllocationId {
    uint64_t value = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept { return value != 0u; }
    [[nodiscard]] constexpr bool operator==(const PhysicalAllocationId& other) const noexcept {
        return value == other.value;
    }
    [[nodiscard]] constexpr bool operator!=(const PhysicalAllocationId& other) const noexcept {
        return value != other.value;
    }
};

// Full active/candidate version identity (camera-target.md §4).
struct TargetVersionIdentity {
    LogicalTargetHandle handle{};
    uint64_t descRevision = 0u;
    uint64_t bindingSeq = 0u;
    uint64_t contentVersion = 0u;
    uint32_t deviceEpoch = 0u;
    PhysicalAllocationId physicalAllocId{};
    SubresourceRange viewRange{};
    uint32_t width = 0u;
    uint32_t height = 0u;
    bool valid = false;
};

enum class LeaseAccessKind : uint8_t {
    WriteAttachment = 0,
    ReadSampled = 1,
    ReadCopySrc = 2,
    SnapshotHold = 3,
};
static_assert(sizeof(LeaseAccessKind) == 1u);

[[nodiscard]] constexpr bool IsValidLeaseAccessKind(LeaseAccessKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(LeaseAccessKind::SnapshotHold);
}

[[nodiscard]] constexpr bool IsValidTargetSampleCount(uint32_t sampleCount) noexcept {
    return sampleCount == 1u || sampleCount == 2u || sampleCount == 4u || sampleCount == 8u;
}

[[nodiscard]] constexpr bool IsValidTargetDeviceCapabilities(const TargetDeviceCapabilities& caps) noexcept {
    return caps.maxTextureDimension2D > 0u && (caps.sampleCountMask & 0x0Fu) != 0u &&
           caps.readbackRowAlignmentBytes > 0u && caps.readbackOffsetAlignmentBytes > 0u &&
           caps.maxSingleAllocationBytes > 0u;
}

// Per-consumer frame lease bound to an exact target identity (camera-target.md §4).
struct FrameLease {
    TargetVersionIdentity identity{};
    uint64_t leaseId = 0u;
    uint64_t frameAttempt = 0u;
    LeaseAccessKind access = LeaseAccessKind::ReadSampled;
    SubmissionFenceToken lastUseToken{};
    bool committed = false;
    bool active = false;
};

// Computed staging footprint for an async color readback (target-backends.md §6).
struct ReadbackFootprint {
    uint32_t regionWidth = 0u;
    uint32_t regionHeight = 0u;
    uint32_t bytesPerPixel = 4u;
    uint64_t rowPayloadBytes = 0u;        // b = bpp * w
    uint64_t physicalRowPitchBytes = 0u;  // p = alignUp(b, rowAlign)
    uint64_t alignedOffsetBytes = 0u;     // o = alignUp(startOffset, offsetAlign)
    uint64_t validEndOffsetBytes = 0u;    // o + (h - 1) * p + b
    uint64_t reservedEndOffsetBytes = 0u; // o + h * p
    uint64_t totalPayloadBytes = 0u;      // b * h
    uint64_t totalStagingBytes = 0u;      // p * h
    uint64_t totalPaddingBytes = 0u;      // (p - b) * h
};

// Premultiplied linear RGBA color for group alpha compositing checks (V13 / V16).
struct PremulColorRGBA {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 0.0f;
};

struct PremulColorRGBA8 {
    uint8_t r = 0u;
    uint8_t g = 0u;
    uint8_t b = 0u;
    uint8_t a = 0u;
};

// ---- Pure checked math & compositing helpers --------------------------------

[[nodiscard]] constexpr uint32_t BytesPerPixelForFormat(TargetFormat format) noexcept {
    switch (format) {
        case TargetFormat::RGBA8Unorm:
        case TargetFormat::RGBA8Srgb:
        case TargetFormat::D24UnormS8Uint:
        case TargetFormat::D32Float:
            return 4u;
        case TargetFormat::S8Uint:
            return 1u;
        case TargetFormat::Undefined:
            return 0u;
    }
    return 0u;
}

[[nodiscard]] constexpr bool TryMulU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (a != 0u && b > (UINT64_MAX / a)) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool TryAddU64(uint64_t a, uint64_t b, uint64_t& out) noexcept {
    if (b > (UINT64_MAX - a)) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool TryAlignUpU64(uint64_t value, uint64_t alignment, uint64_t& out) noexcept {
    if (alignment == 0u) {
        return false;
    }
    if (alignment == 1u) {
        out = value;
        return true;
    }
    const uint64_t rem = value % alignment;
    if (rem == 0u) {
        out = value;
        return true;
    }
    return TryAddU64(value, alignment - rem, out);
}

[[nodiscard]] inline Result<uint64_t> CheckedMulU64(uint64_t a, uint64_t b) noexcept {
    uint64_t prod = 0u;
    if (!TryMulU64(a, b, prod)) {
        return Result<uint64_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView("Targets.Math"), StringView("uint64 multiplication overflow"), 0});
    }
    return Result<uint64_t>::Success(prod);
}

[[nodiscard]] inline Result<uint64_t> CheckedAddU64(uint64_t a, uint64_t b) noexcept {
    uint64_t sum = 0u;
    if (!TryAddU64(a, b, sum)) {
        return Result<uint64_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView("Targets.Math"), StringView("uint64 addition overflow"), 0});
    }
    return Result<uint64_t>::Success(sum);
}

[[nodiscard]] inline Result<uint64_t> CheckedAlignUpU64(uint64_t value, uint64_t alignment) noexcept {
    if (alignment == 0u) {
        return Result<uint64_t>::Failure(
            Error{ErrorCode::InvalidAlignment, StringView("Targets.Math"), StringView("alignment must be non-zero"), 0});
    }
    uint64_t aligned = 0u;
    if (!TryAlignUpU64(value, alignment, aligned)) {
        return Result<uint64_t>::Failure(
            Error{ErrorCode::SizeOverflow, StringView("Targets.Math"), StringView("uint64 addition overflow"), 0});
    }
    return Result<uint64_t>::Success(aligned);
}

// Computes total byte size of a RenderTextureDesc (color + optional depth-stencil)
// with overflow-checked wide integer arithmetic.
[[nodiscard]] inline Result<uint64_t> ComputeTargetTotalBytesChecked(const RenderTextureDesc& desc) noexcept {
    if (desc.width == 0u || desc.height == 0u || desc.sampleCount == 0u || desc.arrayLayers == 0u ||
        desc.mipLevels == 0u) {
        return Result<uint64_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                               StringView("target dimensions/samples/layers/mips must be > 0"), 0});
    }
    const uint32_t colorBpp = BytesPerPixelForFormat(desc.colorFormat);
    if (colorBpp == 0u) {
        return Result<uint64_t>::Failure(
            Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"), StringView("unsupported color format"), 0});
    }

    const Result<uint64_t> pixels = CheckedMulU64(desc.width, desc.height);
    if (pixels.IsErr()) return pixels;
    const Result<uint64_t> colorSlice = CheckedMulU64(pixels.Value(), colorBpp);
    if (colorSlice.IsErr()) return colorSlice;
    const Result<uint64_t> colorSampled = CheckedMulU64(colorSlice.Value(), desc.sampleCount);
    if (colorSampled.IsErr()) return colorSampled;
    const Result<uint64_t> colorLayered = CheckedMulU64(colorSampled.Value(), desc.arrayLayers);
    if (colorLayered.IsErr()) return colorLayered;

    uint64_t total = colorLayered.Value();
    if (desc.hasDepthStencil) {
        const uint32_t dsBpp = BytesPerPixelForFormat(desc.depthStencilFormat);
        if (dsBpp == 0u) {
            return Result<uint64_t>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                                   StringView("unsupported depth-stencil format"), 0});
        }
        const Result<uint64_t> dsSlice = CheckedMulU64(pixels.Value(), dsBpp);
        if (dsSlice.IsErr()) return dsSlice;
        const Result<uint64_t> dsSampled = CheckedMulU64(dsSlice.Value(), desc.sampleCount);
        if (dsSampled.IsErr()) return dsSampled;
        const Result<uint64_t> dsLayered = CheckedMulU64(dsSampled.Value(), desc.arrayLayers);
        if (dsLayered.IsErr()) return dsLayered;
        const Result<uint64_t> summed = CheckedAddU64(total, dsLayered.Value());
        if (summed.IsErr()) return summed;
        total = summed.Value();
    }
    return Result<uint64_t>::Success(total);
}

// Validates a RenderTextureDesc against Tier-1 / device capabilities (target-backends.md §2).
[[nodiscard]] inline Result<void> ValidateRenderTextureDesc(const RenderTextureDesc& desc,
                                                            const TargetDeviceCapabilities& caps) noexcept {
    if (desc.width == 0u || desc.height == 0u) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                           StringView("RenderTexture dimensions must be strictly positive"), 0});
    }
    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(desc.clearColor[i])) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                               StringView("clearColor must be finite"), 0});
        }
    }
    if (desc.arrayLayers != 1u || desc.mipLevels != 1u) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("Tier-1 RenderTexture requires 1 array layer and 1 mip level"), 0});
    }
    if (desc.colorFormat != TargetFormat::RGBA8Unorm) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("Tier-1 RenderTexture requires RGBA8Unorm color format"), 0});
    }
    if (!IsValidTargetColorEncoding(desc.colorEncoding) || !IsValidTargetAlphaMode(desc.alphaMode) ||
        !IsValidTargetRetentionPolicy(desc.retention)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                           StringView("invalid colorEncoding, alphaMode, or retention policy enum"), 0});
    }
    if (desc.width > caps.maxTextureDimension2D || desc.height > caps.maxTextureDimension2D) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Targets.Desc"),
                                           StringView("RenderTexture dimensions exceed device maxTextureDimension2D"), 0});
    }
    // Check sample count bitmask (1, 2, 4, 8 -> mask bit 1, 2, 4, 8).
    if (!IsValidTargetSampleCount(desc.sampleCount) || (caps.sampleCountMask & desc.sampleCount) == 0u) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("requested sampleCount not supported by device"), 0});
    }
    if (desc.usage == TargetUsageFlags::None || !IsValidTargetUsageFlags(desc.usage)) {
        return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                           StringView("RenderTexture usage flags empty or contain unknown bits"), 0});
    }
    if (HasUsage(desc.usage, TargetUsageFlags::ColorAttachment) &&
        (!caps.supportsRgba8RenderAttachment || !caps.supportsRgba8Blendable)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("device lacks RGBA8 blendable color attachment capability"), 0});
    }
    if (HasUsage(desc.usage, TargetUsageFlags::Sampled) &&
        (!caps.supportsRgba8Sampled || !caps.supportsRgba8LinearFilter)) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("device lacks RGBA8 linear sampled texture capability"), 0});
    }
    if (HasUsage(desc.usage, TargetUsageFlags::CopySrc) && !caps.supportsRgba8CopySrc) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("device lacks RGBA8 copySrc capability"), 0});
    }
    if (HasUsage(desc.usage, TargetUsageFlags::CopyDst) && !caps.supportsRgba8CopyDst) {
        return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                           StringView("device lacks RGBA8 copyDst capability"), 0});
    }
    if (desc.hasDepthStencil) {
        if (!IsDepthStencilFormat(desc.depthStencilFormat)) {
            return Result<void>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Desc"),
                                               StringView("invalid depth-stencil format"), 0});
        }
        if (!caps.supportsDepthStencil) {
            return Result<void>::Failure(Error{ErrorCode::UnsupportedPlatform, StringView("Targets.Desc"),
                                               StringView("device lacks depth-stencil attachment capability"), 0});
        }
    }

    const Result<uint64_t> bytesRes = ComputeTargetTotalBytesChecked(desc);
    if (bytesRes.IsErr()) {
        return Result<void>::Failure(bytesRes.GetError());
    }
    if (bytesRes.Value() > caps.maxSingleAllocationBytes) {
        return Result<void>::Failure(Error{ErrorCode::OutOfCapacity, StringView("Targets.Desc"),
                                           StringView("RenderTexture allocation exceeds maxSingleAllocationBytes"), 0});
    }
    return Result<void>::Success();
}

// Computes exact readback row pitch, aligned offset, valid end, and reserved end
// with overflow protection (target-backends.md §6).
[[nodiscard]] inline Result<ReadbackFootprint> ComputeReadbackFootprintChecked(uint32_t texWidth, uint32_t texHeight,
                                                                               PixelSubRect region,
                                                                               uint32_t bytesPerPixel,
                                                                               uint32_t rowAlignBytes,
                                                                               uint64_t startOffsetBytes,
                                                                               uint32_t offsetAlignBytes) noexcept {
    if (texWidth == 0u || texHeight == 0u || bytesPerPixel == 0u) {
        return Result<ReadbackFootprint>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Readback"),
                                                        StringView("invalid texture dimensions or bytesPerPixel"), 0});
    }
    if (!region.IsContainedIn(texWidth, texHeight)) {
        return Result<ReadbackFootprint>::Failure(Error{ErrorCode::InvalidArgument, StringView("Targets.Readback"),
                                                        StringView("readback region empty or out of texture bounds"), 0});
    }
    const Result<uint64_t> rowPayload = CheckedMulU64(region.width, bytesPerPixel);
    if (rowPayload.IsErr()) return Result<ReadbackFootprint>::Failure(rowPayload.GetError());

    const Result<uint64_t> rowPitch = CheckedAlignUpU64(rowPayload.Value(), rowAlignBytes);
    if (rowPitch.IsErr()) return Result<ReadbackFootprint>::Failure(rowPitch.GetError());

    const Result<uint64_t> alignedStart = CheckedAlignUpU64(startOffsetBytes, offsetAlignBytes);
    if (alignedStart.IsErr()) return Result<ReadbackFootprint>::Failure(alignedStart.GetError());

    const Result<uint64_t> totalPayload = CheckedMulU64(rowPayload.Value(), region.height);
    if (totalPayload.IsErr()) return Result<ReadbackFootprint>::Failure(totalPayload.GetError());

    const Result<uint64_t> totalStaging = CheckedMulU64(rowPitch.Value(), region.height);
    if (totalStaging.IsErr()) return Result<ReadbackFootprint>::Failure(totalStaging.GetError());

    const Result<uint64_t> rowsBeforeLast = CheckedMulU64(rowPitch.Value(), static_cast<uint64_t>(region.height - 1u));
    if (rowsBeforeLast.IsErr()) return Result<ReadbackFootprint>::Failure(rowsBeforeLast.GetError());

    const Result<uint64_t> validSpan = CheckedAddU64(rowsBeforeLast.Value(), rowPayload.Value());
    if (validSpan.IsErr()) return Result<ReadbackFootprint>::Failure(validSpan.GetError());

    const Result<uint64_t> validEnd = CheckedAddU64(alignedStart.Value(), validSpan.Value());
    if (validEnd.IsErr()) return Result<ReadbackFootprint>::Failure(validEnd.GetError());

    const Result<uint64_t> reservedEnd = CheckedAddU64(alignedStart.Value(), totalStaging.Value());
    if (reservedEnd.IsErr()) return Result<ReadbackFootprint>::Failure(reservedEnd.GetError());

    ReadbackFootprint fp{};
    fp.regionWidth = region.width;
    fp.regionHeight = region.height;
    fp.bytesPerPixel = bytesPerPixel;
    fp.rowPayloadBytes = rowPayload.Value();
    fp.physicalRowPitchBytes = rowPitch.Value();
    fp.alignedOffsetBytes = alignedStart.Value();
    fp.validEndOffsetBytes = validEnd.Value();
    fp.reservedEndOffsetBytes = reservedEnd.Value();
    fp.totalPayloadBytes = totalPayload.Value();
    fp.totalStagingBytes = totalStaging.Value();
    fp.totalPaddingBytes = totalStaging.Value() - totalPayload.Value();
    return Result<ReadbackFootprint>::Success(fp);
}

// ---- Premultiplied Alpha Group Compositing (V13 / V16) ----------------------

[[nodiscard]] inline constexpr float Clamp01(float v) noexcept {
    return !(v > 0.0f) ? 0.0f : (v > 1.0f ? 1.0f : v);
}

// Premultiplied Porter-Duff Source-Over: out = src + dst * (1 - src.a).
[[nodiscard]] inline constexpr PremulColorRGBA BlendPremulOver(PremulColorRGBA dst, PremulColorRGBA src) noexcept {
    const float invSrcA = 1.0f - src.a;
    return PremulColorRGBA{
        src.r + dst.r * invSrcA,
        src.g + dst.g * invSrcA,
        src.b + dst.b * invSrcA,
        src.a + dst.a * invSrcA,
    };
}

// Scales all 4 premultiplied channels uniformly by group opacity (zero opacity zeroes additive RGB too).
[[nodiscard]] inline constexpr PremulColorRGBA ApplyGroupOpacityPremul(PremulColorRGBA groupColor,
                                                                       float groupOpacity) noexcept {
    const float op = Clamp01(groupOpacity);
    return PremulColorRGBA{
        groupColor.r * op,
        groupColor.g * op,
        groupColor.b * op,
        groupColor.a * op,
    };
}

// Isolated offscreen group compositing (camera-target.md §5.4, V13):
// 1. Clear isolated group target to transparent black (0,0,0,0).
// 2. Draw all primitives into the isolated target with premultiplied Source-Over.
// 3. Multiply the composited group result by groupOpacity (all 4 channels).
// 4. Composite the attenuated group over backdrop.
// For two alpha=0.5 primitives at groupOpacity=0.5 over transparent black:
//   isolated alpha = 0.75 -> group faded alpha = 0.375 (NOT 0.4375).
[[nodiscard]] inline PremulColorRGBA CompositeIsolatedGroupPremul(
    Span<const PremulColorRGBA> primitives,
    float groupOpacity,
    PremulColorRGBA backdrop = PremulColorRGBA{0.0f, 0.0f, 0.0f, 0.0f}) noexcept {
    PremulColorRGBA isolated{0.0f, 0.0f, 0.0f, 0.0f};
    for (size_t i = 0; i < primitives.Size(); ++i) {
        isolated = BlendPremulOver(isolated, primitives[i]);
    }
    const PremulColorRGBA faded = ApplyGroupOpacityPremul(isolated, groupOpacity);
    return BlendPremulOver(backdrop, faded);
}

// Erroneous per-element attenuation formula provided ONLY as a negative reference check
// (produces 0.4375 for two 0.5-alpha primitives at 0.5 opacity).
[[nodiscard]] inline PremulColorRGBA CompositePerElementAttenuationReference(
    Span<const PremulColorRGBA> primitives,
    float elementOpacity,
    PremulColorRGBA backdrop = PremulColorRGBA{0.0f, 0.0f, 0.0f, 0.0f}) noexcept {
    PremulColorRGBA acc = backdrop;
    for (size_t i = 0; i < primitives.Size(); ++i) {
        acc = BlendPremulOver(acc, ApplyGroupOpacityPremul(primitives[i], elementOpacity));
    }
    return acc;
}

[[nodiscard]] inline uint8_t Float01ToU8(float v) noexcept {
    const float clamped = Clamp01(v);
    return static_cast<uint8_t>(std::floor(clamped * 255.0f + 0.5f));
}

[[nodiscard]] inline PremulColorRGBA8 PackPremulRGBA8(PremulColorRGBA c) noexcept {
    return PremulColorRGBA8{Float01ToU8(c.r), Float01ToU8(c.g), Float01ToU8(c.b), Float01ToU8(c.a)};
}

// Computes backend-specific native scissor Y for WebGL2/GLES3 vs top-left backends (target-backends.md §4, §7).
// Clamps to 0 on out-of-bounds logical rect to prevent unsigned underflow.
[[nodiscard]] inline constexpr uint32_t ComputeWebGL2NativeScissorY(uint32_t targetHeight, uint32_t logicalY,
                                                                    uint32_t logicalHeight,
                                                                    bool isDefaultFramebuffer) noexcept {
    if (!isDefaultFramebuffer) {
        return logicalY;
    }
    if (logicalY >= targetHeight || logicalHeight > (targetHeight - logicalY)) {
        return 0u;
    }
    return (targetHeight - logicalY) - logicalHeight;
}

// Layout & compile-time invariants for target types.
static_assert(std::is_trivially_copyable_v<SubresourceRange>);
static_assert(std::is_standard_layout_v<SubresourceRange>);
static_assert(std::is_trivially_copyable_v<PixelSubRect>);
static_assert(std::is_standard_layout_v<PixelSubRect>);
static_assert(sizeof(PixelSubRect) == 16u);
static_assert(std::is_trivially_copyable_v<RenderTextureDesc>);
static_assert(std::is_standard_layout_v<RenderTextureDesc>);
static_assert(std::is_trivially_copyable_v<TargetDeviceCapabilities>);
static_assert(std::is_standard_layout_v<TargetDeviceCapabilities>);
static_assert(std::is_trivially_copyable_v<LogicalTargetHandle>);
static_assert(std::is_standard_layout_v<LogicalTargetHandle>);
static_assert(sizeof(LogicalTargetHandle) == 16u);
static_assert(std::is_trivially_copyable_v<SubmissionFenceToken>);
static_assert(std::is_standard_layout_v<SubmissionFenceToken>);
static_assert(sizeof(SubmissionFenceToken) == 16u);
static_assert(std::is_trivially_copyable_v<PhysicalAllocationId>);
static_assert(std::is_standard_layout_v<PhysicalAllocationId>);
static_assert(sizeof(PhysicalAllocationId) == 8u);
static_assert(std::is_trivially_copyable_v<TargetVersionIdentity>);
static_assert(std::is_standard_layout_v<TargetVersionIdentity>);
static_assert(std::is_trivially_copyable_v<FrameLease>);
static_assert(std::is_standard_layout_v<FrameLease>);
static_assert(std::is_trivially_copyable_v<ReadbackFootprint>);
static_assert(std::is_standard_layout_v<ReadbackFootprint>);
static_assert(std::is_trivially_copyable_v<PremulColorRGBA>);
static_assert(std::is_standard_layout_v<PremulColorRGBA>);
static_assert(sizeof(PremulColorRGBA) == 16u);
static_assert(std::is_trivially_copyable_v<PremulColorRGBA8>);
static_assert(std::is_standard_layout_v<PremulColorRGBA8>);
static_assert(sizeof(PremulColorRGBA8) == 4u);

namespace target_type_invariants {

[[nodiscard]] constexpr bool VerifyTargetTypeInvariants() noexcept {
    if (!IsValidTargetFormat(TargetFormat::RGBA8Unorm) || IsValidTargetFormat(static_cast<TargetFormat>(99u)) ||
        !IsColorTargetFormat(TargetFormat::RGBA8Unorm) || IsColorTargetFormat(TargetFormat::D24UnormS8Uint) ||
        !IsDepthStencilFormat(TargetFormat::D24UnormS8Uint) || IsDepthStencilFormat(TargetFormat::RGBA8Unorm)) {
        return false;
    }
    if (!IsValidTargetUsageFlags(TargetUsageFlags::ColorAttachment | TargetUsageFlags::Sampled) ||
        IsValidTargetUsageFlags(static_cast<TargetUsageFlags>(1u << 10))) {
        return false;
    }
    if (!IsValidSubresourceAspect(SubresourceAspect::Color | SubresourceAspect::Depth) ||
        IsValidSubresourceAspect(static_cast<SubresourceAspect>(0x80u))) {
        return false;
    }
    if (!IsValidTargetSampleCount(1u) || !IsValidTargetSampleCount(8u) || IsValidTargetSampleCount(3u) ||
        IsValidTargetSampleCount(0u)) {
        return false;
    }
    if (!IsValidTargetDeviceCapabilities(TargetDeviceCapabilities{})) {
        return false;
    }
    if (!IsValidLeaseAccessKind(LeaseAccessKind::SnapshotHold) ||
        IsValidLeaseAccessKind(static_cast<LeaseAccessKind>(9u))) {
        return false;
    }

    // SubresourceRange overflow & unknown-aspect rejection.
    constexpr SubresourceRange kGoodSub{0u, 1u, 0u, 1u, SubresourceAspect::Color};
    constexpr SubresourceRange kOverflowMip{UINT32_MAX, 2u, 0u, 1u, SubresourceAspect::Color};
    constexpr SubresourceRange kBadAspect{0u, 1u, 0u, 1u, static_cast<SubresourceAspect>(0x80u)};
    if (!kGoodSub.IsValid() || kOverflowMip.IsValid() || kBadAspect.IsValid() || kGoodSub.Overlaps(kBadAspect)) {
        return false;
    }

    // PixelSubRect overflow-safe containment.
    constexpr PixelSubRect kOverflowRect{UINT32_MAX, 0u, 2u, 1u};
    constexpr PixelSubRect kEmptyRect{0u, 0u, 0u, 4u};
    constexpr PixelSubRect kValidRect{4u, 4u, 8u, 8u};
    if (kOverflowRect.IsContainedIn(64u, 64u) || kEmptyRect.IsContainedIn(64u, 64u) ||
        !kValidRect.IsContainedIn(12u, 12u) || kValidRect.IsContainedIn(11u, 12u)) {
        return false;
    }

    // Checked U64 arithmetic & alignment overflow guards.
    uint64_t out = 0u;
    if (TryMulU64(UINT64_MAX, 2u, out) || TryAddU64(UINT64_MAX, 1u, out) || TryAlignUpU64(16u, 0u, out) ||
        TryAlignUpU64(UINT64_MAX, 256u, out) || !TryAlignUpU64(257u, 256u, out) || out != 512u) {
        return false;
    }

    // NaN/Inf-safe Clamp01 & WebGL2 scissor underflow guard.
    if (Clamp01(std::numeric_limits<float>::quiet_NaN()) != 0.0f ||
        Clamp01(-std::numeric_limits<float>::infinity()) != 0.0f ||
        Clamp01(std::numeric_limits<float>::infinity()) != 1.0f || Clamp01(0.5f) != 0.5f) {
        return false;
    }
    if (ComputeWebGL2NativeScissorY(129u, 3u, 5u, true) != 121u ||
        ComputeWebGL2NativeScissorY(129u, 3u, 5u, false) != 3u ||
        ComputeWebGL2NativeScissorY(10u, 8u, 5u, true) != 0u ||
        ComputeWebGL2NativeScissorY(10u, 12u, 1u, true) != 0u) {
        return false;
    }

    // Premul blending sanity check.
    constexpr PremulColorRGBA kHalf{0.5f, 0.0f, 0.0f, 0.5f};
    constexpr PremulColorRGBA kTwo = BlendPremulOver(kHalf, kHalf);
    if (kTwo.a != 0.75f || ApplyGroupOpacityPremul(kTwo, 0.5f).a != 0.375f ||
        ApplyGroupOpacityPremul(kTwo, std::numeric_limits<float>::quiet_NaN()).a != 0.0f) {
        return false;
    }
    return true;
}

static_assert(VerifyTargetTypeInvariants());

} // namespace target_type_invariants

} // namespace nova::presentation::targets
