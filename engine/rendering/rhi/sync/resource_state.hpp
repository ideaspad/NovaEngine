#pragma once

#include <stdint.h>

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

[[nodiscard]] constexpr PipelineStage operator|(PipelineStage a, PipelineStage b) noexcept {
    return static_cast<PipelineStage>(static_cast<u64>(a) | static_cast<u64>(b));
}
[[nodiscard]] constexpr PipelineStage operator&(PipelineStage a, PipelineStage b) noexcept {
    return static_cast<PipelineStage>(static_cast<u64>(a) & static_cast<u64>(b));
}
[[nodiscard]] constexpr bool AnyStage(PipelineStage value) noexcept { return static_cast<u64>(value) != 0; }
[[nodiscard]] constexpr bool HasAnyStage(PipelineStage set, PipelineStage mask) noexcept {
    return (static_cast<u64>(set) & static_cast<u64>(mask)) != 0;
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
[[nodiscard]] constexpr bool AnyAccess(AccessFlags value) noexcept { return static_cast<u64>(value) != 0; }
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

[[nodiscard]] inline const char* ResourceLayoutName(ResourceLayout layout) noexcept {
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

[[nodiscard]] inline ResourceUse MakeBufferUse(u64 handle, u64 offset, u64 sizeBytes, PipelineStage stages,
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

[[nodiscard]] inline ResourceUse MakeTextureUse(u64 handle, u32 baseMip, u32 mipCount, u32 baseLayer, u32 layerCount,
                                                TextureAspect aspect, PipelineStage stages, AccessFlags access,
                                                ResourceLayout layout, bool writes, bool needsOldContents = false,
                                                bool fullCoverage = false, bool initializesContents = false,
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

[[nodiscard]] inline bool BarriersEqual(const Barrier& a, const Barrier& b) noexcept {
    return a.kind == b.kind && a.handle == b.handle && a.bufferOffset == b.bufferOffset &&
           a.bufferSize == b.bufferSize && a.baseMipLevel == b.baseMipLevel && a.mipLevelCount == b.mipLevelCount &&
           a.baseArrayLayer == b.baseArrayLayer && a.layerCount == b.layerCount && a.aspect == b.aspect &&
           a.srcStageMask == b.srcStageMask && a.dstStageMask == b.dstStageMask &&
           a.srcAccessMask == b.srcAccessMask && a.dstAccessMask == b.dstAccessMask &&
           a.oldLayout == b.oldLayout && a.newLayout == b.newLayout;
}

} // namespace nova::rhi
