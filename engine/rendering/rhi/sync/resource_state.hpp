#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "device/rhi_types.hpp"
#include "device/handles.hpp"

namespace nova::rhi {

enum class PipelineStage : u64 {
    None = 0,
    TopOfPipe = UINT64_C(1) << 0,
    VertexInput = UINT64_C(1) << 1,
    VertexShader = UINT64_C(1) << 2,
    FragmentShader = UINT64_C(1) << 3,
    ColorAttachmentOutput = UINT64_C(1) << 4,
    DepthStencilAttachment = UINT64_C(1) << 5,
    ComputeShader = UINT64_C(1) << 6,
    Transfer = UINT64_C(1) << 7,
    Host = UINT64_C(1) << 8,
    DrawIndirect = UINT64_C(1) << 9,
    AllCommands = (UINT64_C(1) << 0) | (UINT64_C(1) << 1) | (UINT64_C(1) << 2) | (UINT64_C(1) << 3) |
                  (UINT64_C(1) << 4) | (UINT64_C(1) << 5) | (UINT64_C(1) << 6) | (UINT64_C(1) << 7) |
                  (UINT64_C(1) << 8) | (UINT64_C(1) << 9),
};

inline constexpr u64 kAllPipelineStageBits = static_cast<u64>(PipelineStage::AllCommands);

[[nodiscard]] constexpr PipelineStage operator|(PipelineStage a, PipelineStage b) noexcept {
    return static_cast<PipelineStage>(static_cast<u64>(a) | static_cast<u64>(b));
}
[[nodiscard]] constexpr PipelineStage operator&(PipelineStage a, PipelineStage b) noexcept {
    return static_cast<PipelineStage>(static_cast<u64>(a) & static_cast<u64>(b));
}
constexpr PipelineStage& operator|=(PipelineStage& a, PipelineStage b) noexcept {
    a = a | b;
    return a;
}
constexpr PipelineStage& operator&=(PipelineStage& a, PipelineStage b) noexcept {
    a = a & b;
    return a;
}
[[nodiscard]] constexpr bool AnyStage(PipelineStage value) noexcept { return static_cast<u64>(value) != 0; }
[[nodiscard]] constexpr bool HasAnyStage(PipelineStage set, PipelineStage mask) noexcept {
    return (static_cast<u64>(set) & static_cast<u64>(mask)) != 0;
}
[[nodiscard]] constexpr bool HasAllPipelineStages(PipelineStage set, PipelineStage required) noexcept {
    const u64 req = static_cast<u64>(required);
    return req != 0u && (static_cast<u64>(set) & req) == req;
}
[[nodiscard]] constexpr bool IsValidPipelineStageMask(PipelineStage stages) noexcept {
    return (static_cast<u64>(stages) & ~kAllPipelineStageBits) == 0u;
}

enum class AccessFlags : u64 {
    None = 0,
    VertexBufferRead = UINT64_C(1) << 0,
    IndexBufferRead = UINT64_C(1) << 1,
    UniformRead = UINT64_C(1) << 2,
    SampledTextureRead = UINT64_C(1) << 3,
    StorageRead = UINT64_C(1) << 4,
    StorageWrite = UINT64_C(1) << 5,
    ColorAttachmentRead = UINT64_C(1) << 6,
    ColorAttachmentWrite = UINT64_C(1) << 7,
    DepthStencilRead = UINT64_C(1) << 8,
    DepthStencilWrite = UINT64_C(1) << 9,
    TransferRead = UINT64_C(1) << 10,
    TransferWrite = UINT64_C(1) << 11,
    IndirectRead = UINT64_C(1) << 12,
    MemoryRead = UINT64_C(1) << 13,
    MemoryWrite = UINT64_C(1) << 14,
    HostRead = UINT64_C(1) << 15,
};

[[nodiscard]] constexpr AccessFlags operator|(AccessFlags a, AccessFlags b) noexcept {
    return static_cast<AccessFlags>(static_cast<u64>(a) | static_cast<u64>(b));
}
[[nodiscard]] constexpr AccessFlags operator&(AccessFlags a, AccessFlags b) noexcept {
    return static_cast<AccessFlags>(static_cast<u64>(a) & static_cast<u64>(b));
}
constexpr AccessFlags& operator|=(AccessFlags& a, AccessFlags b) noexcept {
    a = a | b;
    return a;
}
constexpr AccessFlags& operator&=(AccessFlags& a, AccessFlags b) noexcept {
    a = a & b;
    return a;
}
[[nodiscard]] constexpr bool AnyAccess(AccessFlags value) noexcept { return static_cast<u64>(value) != 0; }
[[nodiscard]] constexpr bool HasAnyAccess(AccessFlags set, AccessFlags mask) noexcept {
    return (static_cast<u64>(set) & static_cast<u64>(mask)) != 0u;
}
[[nodiscard]] constexpr bool HasAllAccess(AccessFlags set, AccessFlags required) noexcept {
    const u64 req = static_cast<u64>(required);
    return req != 0u && (static_cast<u64>(set) & req) == req;
}
[[nodiscard]] constexpr AccessFlags AllWriteAccess() noexcept {
    return AccessFlags::StorageWrite | AccessFlags::ColorAttachmentWrite | AccessFlags::DepthStencilWrite |
           AccessFlags::TransferWrite | AccessFlags::MemoryWrite;
}
[[nodiscard]] constexpr AccessFlags AllReadAccess() noexcept {
    return AccessFlags::VertexBufferRead | AccessFlags::IndexBufferRead | AccessFlags::UniformRead |
           AccessFlags::SampledTextureRead | AccessFlags::StorageRead | AccessFlags::ColorAttachmentRead |
           AccessFlags::DepthStencilRead | AccessFlags::TransferRead | AccessFlags::IndirectRead |
           AccessFlags::MemoryRead | AccessFlags::HostRead;
}
[[nodiscard]] constexpr AccessFlags AllKnownAccess() noexcept { return AllReadAccess() | AllWriteAccess(); }
inline constexpr u64 kAllAccessFlagBits = static_cast<u64>(AllKnownAccess());

[[nodiscard]] constexpr bool HasWriteAccess(AccessFlags access) noexcept {
    return (static_cast<u64>(access) & static_cast<u64>(AllWriteAccess())) != 0u;
}
[[nodiscard]] constexpr bool HasReadAccess(AccessFlags access) noexcept {
    return (static_cast<u64>(access) & static_cast<u64>(AllReadAccess())) != 0u;
}
[[nodiscard]] constexpr bool IsValidAccessFlags(AccessFlags access) noexcept {
    return (static_cast<u64>(access) & ~kAllAccessFlagBits) == 0u;
}

enum class ResourceLayout : u8 {
    Undefined = 0,
    General,
    ShaderReadOnly,
    ColorAttachment,
    DepthStencilAttachment,
    DepthStencilReadOnly,
    CopySrc,
    CopyDst,
    Present,
};

[[nodiscard]] constexpr bool IsKnownResourceLayout(ResourceLayout layout) noexcept {
    return static_cast<u8>(layout) <= static_cast<u8>(ResourceLayout::Present);
}
[[nodiscard]] constexpr bool IsValidTargetResourceLayout(ResourceLayout layout) noexcept {
    return layout != ResourceLayout::Undefined && IsKnownResourceLayout(layout);
}
[[nodiscard]] constexpr bool IsKnownTextureAspect(TextureAspect aspect) noexcept {
    return static_cast<u8>(aspect) <= static_cast<u8>(TextureAspect::All);
}

[[nodiscard]] constexpr const char* ResourceLayoutName(ResourceLayout layout) noexcept {
    switch (layout) {
        case ResourceLayout::Undefined: return "Undefined";
        case ResourceLayout::General: return "General";
        case ResourceLayout::ShaderReadOnly: return "ShaderReadOnly";
        case ResourceLayout::ColorAttachment: return "ColorAttachment";
        case ResourceLayout::DepthStencilAttachment: return "DepthStencilAttachment";
        case ResourceLayout::DepthStencilReadOnly: return "DepthStencilReadOnly";
        case ResourceLayout::CopySrc: return "CopySrc";
        case ResourceLayout::CopyDst: return "CopyDst";
        case ResourceLayout::Present: return "Present";
    }
    return "Unknown";
}

struct ResourceState {
    PipelineStage stages = PipelineStage::None;
    AccessFlags access = AccessFlags::None;
    ResourceLayout layout = ResourceLayout::Undefined;
};

struct Barrier {
    ResourceKind kind = ResourceKind::Buffer;
    u64 handle = 0;
    u64 bufferOffset = 0;
    u64 bufferSize = 0;
    u32 baseMipLevel = 0;
    u32 mipLevelCount = 1;
    u32 baseArrayLayer = 0;
    u32 layerCount = 1;
    TextureAspect aspect = TextureAspect::Color;
    PipelineStage srcStageMask = PipelineStage::None;
    PipelineStage dstStageMask = PipelineStage::None;
    AccessFlags srcAccessMask = AccessFlags::None;
    AccessFlags dstAccessMask = AccessFlags::None;
    ResourceLayout oldLayout = ResourceLayout::Undefined;
    ResourceLayout newLayout = ResourceLayout::Undefined;
};

// Explicit usage declaration fed into the three-axis state tracker. Buffer
// ranges use offset/sizeBytes (sizeBytes==0 means the whole buffer). Texture
// uses identify a mip/layer/aspect rectangle.
struct ResourceUse {
    ResourceKind kind = ResourceKind::Buffer;
    u64 handle = 0;
    u64 offset = 0;
    u64 sizeBytes = 0;
    u32 baseMipLevel = 0;
    u32 mipLevelCount = 1;
    u32 baseArrayLayer = 0;
    u32 layerCount = 1;
    TextureAspect aspect = TextureAspect::Color;
    PipelineStage stages = PipelineStage::None;
    AccessFlags access = AccessFlags::None;
    ResourceLayout layout = ResourceLayout::Undefined;
    bool writes = false;
    bool needsOldContents = false;
    bool fullCoverage = false;
    bool initializesContents = false;
    bool discardContents = false;
    u64 scope = 0;
};

[[nodiscard]] constexpr bool HasValidBufferBarrierRange(u64 offset, u64 sizeBytes) noexcept {
    return sizeBytes != 0u && offset <= UINT64_MAX - sizeBytes;
}

[[nodiscard]] constexpr bool HasValidResourceUseBufferRange(u64 offset, u64 sizeBytes) noexcept {
    return sizeBytes == 0u ? (offset == 0u) : (offset <= UINT64_MAX - sizeBytes);
}

[[nodiscard]] constexpr bool HasValidTextureSubresourceRange(u32 baseMipLevel, u32 mipLevelCount,
                                                             u32 baseArrayLayer, u32 layerCount) noexcept {
    return mipLevelCount != 0u && layerCount != 0u && baseMipLevel <= UINT32_MAX - mipLevelCount &&
           baseArrayLayer <= UINT32_MAX - layerCount;
}

[[nodiscard]] constexpr bool IsValidResourceState(const ResourceState& state) noexcept {
    return IsValidPipelineStageMask(state.stages) && IsValidAccessFlags(state.access) &&
           IsKnownResourceLayout(state.layout);
}

[[nodiscard]] constexpr bool IsValidBarrier(const Barrier& barrier) noexcept {
    if (barrier.handle == 0u || !IsValidPipelineStageMask(barrier.srcStageMask) ||
        !IsValidPipelineStageMask(barrier.dstStageMask) || !IsValidAccessFlags(barrier.srcAccessMask) ||
        !IsValidAccessFlags(barrier.dstAccessMask) || !IsKnownResourceLayout(barrier.oldLayout) ||
        !IsKnownResourceLayout(barrier.newLayout)) {
        return false;
    }
    if (barrier.kind == ResourceKind::Buffer) {
        return HasValidBufferBarrierRange(barrier.bufferOffset, barrier.bufferSize);
    }
    if (barrier.kind == ResourceKind::Texture) {
        return IsValidTargetResourceLayout(barrier.newLayout) && IsKnownTextureAspect(barrier.aspect) &&
               HasValidTextureSubresourceRange(barrier.baseMipLevel, barrier.mipLevelCount, barrier.baseArrayLayer,
                                               barrier.layerCount);
    }
    return false;
}

[[nodiscard]] constexpr bool IsValidResourceUse(const ResourceUse& use) noexcept {
    if (use.handle == 0u || use.stages == PipelineStage::None || use.access == AccessFlags::None ||
        !IsValidPipelineStageMask(use.stages) || !IsValidAccessFlags(use.access)) {
        return false;
    }
    const bool hasWrite = HasWriteAccess(use.access);
    if (use.writes && !hasWrite) {
        return false;
    }
    if (!use.writes && (hasWrite || use.discardContents)) {
        return false;
    }
    if (use.kind == ResourceKind::Buffer) {
        return IsKnownResourceLayout(use.layout) && HasValidResourceUseBufferRange(use.offset, use.sizeBytes);
    }
    if (use.kind == ResourceKind::Texture) {
        return IsValidTargetResourceLayout(use.layout) && IsKnownTextureAspect(use.aspect) &&
               HasValidTextureSubresourceRange(use.baseMipLevel, use.mipLevelCount, use.baseArrayLayer,
                                               use.layerCount);
    }
    return false;
}

[[nodiscard]] constexpr ResourceUse MakeBufferUse(u64 handle, u64 offset, u64 sizeBytes, PipelineStage stages,
                                                  AccessFlags access, ResourceLayout layout, bool writes,
                                                  bool needsOldContents = false, bool fullCoverage = false,
                                                  bool initializesContents = false) noexcept {
    ResourceUse use;
    use.kind = ResourceKind::Buffer;
    use.handle = handle;
    use.offset = offset;
    use.sizeBytes = sizeBytes;
    use.stages = stages;
    use.access = access;
    use.layout = layout;
    use.writes = writes;
    use.needsOldContents = needsOldContents;
    use.fullCoverage = fullCoverage;
    use.initializesContents = initializesContents;
    return use;
}

[[nodiscard]] constexpr ResourceUse MakeTextureUse(u64 handle, u32 baseMip, u32 mipCount, u32 baseLayer,
                                                   u32 layerCount, TextureAspect aspect, PipelineStage stages,
                                                   AccessFlags access, ResourceLayout layout, bool writes,
                                                   bool needsOldContents = false, bool fullCoverage = false,
                                                   bool initializesContents = false,
                                                   bool discardContents = false) noexcept {
    ResourceUse use;
    use.kind = ResourceKind::Texture;
    use.handle = handle;
    use.baseMipLevel = baseMip;
    use.mipLevelCount = mipCount;
    use.baseArrayLayer = baseLayer;
    use.layerCount = layerCount;
    use.aspect = aspect;
    use.stages = stages;
    use.access = access;
    use.layout = layout;
    use.writes = writes;
    use.needsOldContents = needsOldContents;
    use.fullCoverage = fullCoverage;
    use.initializesContents = initializesContents;
    use.discardContents = discardContents;
    return use;
}

[[nodiscard]] constexpr bool BarriersEqual(const Barrier& a, const Barrier& b) noexcept {
    return a.kind == b.kind && a.handle == b.handle && a.bufferOffset == b.bufferOffset &&
           a.bufferSize == b.bufferSize && a.baseMipLevel == b.baseMipLevel && a.mipLevelCount == b.mipLevelCount &&
           a.baseArrayLayer == b.baseArrayLayer && a.layerCount == b.layerCount && a.aspect == b.aspect &&
           a.srcStageMask == b.srcStageMask && a.dstStageMask == b.dstStageMask &&
           a.srcAccessMask == b.srcAccessMask && a.dstAccessMask == b.dstAccessMask &&
           a.oldLayout == b.oldLayout && a.newLayout == b.newLayout;
}

// ABI / layout and bitmask invariants.
static_assert(sizeof(PipelineStage) == sizeof(u64), "PipelineStage must remain 64-bit");
static_assert(std::is_same_v<std::underlying_type_t<PipelineStage>, u64>, "PipelineStage underlying type must be u64");
static_assert(kAllPipelineStageBits == ((UINT64_C(1) << 10) - 1u), "PipelineStage::AllCommands must cover bits 0..9");
static_assert(sizeof(AccessFlags) == sizeof(u64), "AccessFlags must remain 64-bit");
static_assert(std::is_same_v<std::underlying_type_t<AccessFlags>, u64>, "AccessFlags underlying type must be u64");
static_assert((AllReadAccess() & AllWriteAccess()) == AccessFlags::None, "Read and write access bits must be disjoint");
static_assert(kAllAccessFlagBits == ((UINT64_C(1) << 16) - 1u), "AllKnownAccess must cover bits 0..15");
static_assert(sizeof(ResourceLayout) == sizeof(u8), "ResourceLayout must remain 8-bit");
static_assert(std::is_same_v<std::underlying_type_t<ResourceLayout>, u8>, "ResourceLayout underlying type must be u8");
static_assert(std::is_trivially_copyable_v<ResourceState> && std::is_standard_layout_v<ResourceState>,
              "ResourceState must remain trivially copyable and standard layout");
static_assert(sizeof(ResourceState) == 24u && alignof(ResourceState) == 8u, "ResourceState ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<Barrier> && std::is_standard_layout_v<Barrier>,
              "Barrier must remain trivially copyable and standard layout");
static_assert(sizeof(Barrier) == 96u && alignof(Barrier) == 8u, "Barrier ABI layout mismatch");
static_assert(std::is_trivially_copyable_v<ResourceUse> && std::is_standard_layout_v<ResourceUse>,
              "ResourceUse must remain trivially copyable and standard layout");
static_assert(sizeof(ResourceUse) == 88u && alignof(ResourceUse) == 8u, "ResourceUse ABI layout mismatch");

static_assert(IsValidPipelineStageMask(PipelineStage::AllCommands));
static_assert(!IsValidPipelineStageMask(static_cast<PipelineStage>(UINT64_C(1) << 10)));
static_assert(IsValidAccessFlags(AllKnownAccess()));
static_assert(!IsValidAccessFlags(static_cast<AccessFlags>(UINT64_C(1) << 16)));
static_assert(IsKnownResourceLayout(ResourceLayout::Undefined));
static_assert(!IsValidTargetResourceLayout(ResourceLayout::Undefined));
static_assert(IsValidTargetResourceLayout(ResourceLayout::Present));
static_assert(!IsKnownResourceLayout(static_cast<ResourceLayout>(9u)));
static_assert(IsKnownTextureAspect(TextureAspect::All));
static_assert(!IsKnownTextureAspect(static_cast<TextureAspect>(4u)));
static_assert(HasValidBufferBarrierRange(UINT64_MAX - 16u, 16u));
static_assert(!HasValidBufferBarrierRange(UINT64_MAX - 15u, 16u));
static_assert(!HasValidBufferBarrierRange(0u, 0u));
static_assert(HasValidResourceUseBufferRange(0u, 0u));
static_assert(!HasValidResourceUseBufferRange(16u, 0u));
static_assert(!HasValidResourceUseBufferRange(UINT64_MAX, 1u));
static_assert(HasValidTextureSubresourceRange(UINT32_MAX - 1u, 1u, 0u, 1u));
static_assert(!HasValidTextureSubresourceRange(UINT32_MAX, 1u, 0u, 1u));
static_assert(!HasValidTextureSubresourceRange(0u, 0u, 0u, 1u));

} // namespace nova::rhi
