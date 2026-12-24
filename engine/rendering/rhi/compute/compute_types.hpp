#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "binding/pipeline.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "resources/descriptors.hpp"
#include "sequence/error.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi::compute {

inline constexpr u32 kComputeContractVersion = 3u;
inline constexpr u32 kMaxComputeBindGroups = 4u;
inline constexpr u32 kMaxComputeBindingsPerGroup = 16u;
inline constexpr u32 kDefaultMaxWorkgroupInvocations = 1024u;
inline constexpr u32 kDefaultMaxSharedMemoryBytes = 65536u;
inline constexpr u32 kIndirectArgsAlignment = 4u;
inline constexpr u32 kDrawIndexedIndirectArgsSize = 20u;

// Checked 32/64-bit arithmetic helpers (particle-compute.md §3, CPP_STYLE.md §4).
[[nodiscard]] constexpr bool IsPow2U32(u32 value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] constexpr bool IsPow2U64(u64 value) noexcept {
    return value != 0u && (value & (value - 1u)) == 0u;
}

[[nodiscard]] constexpr bool CheckedAddU32(u32 a, u32 b, u32& out) noexcept {
    if (b > UINT32_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulU32(u32 a, u32 b, u32& out) noexcept {
    if (a != 0u && b > UINT32_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckedAlignUpU32(u32 value, u32 alignment, u32& out) noexcept {
    if (!IsPow2U32(alignment)) {
        return false;
    }
    const u32 mask = alignment - 1u;
    if (value > UINT32_MAX - mask) {
        return false;
    }
    out = (value + mask) & ~mask;
    return true;
}

[[nodiscard]] constexpr bool CheckedAddU64(u64 a, u64 b, u64& out) noexcept {
    if (b > UINT64_MAX - a) {
        return false;
    }
    out = a + b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulU64(u64 a, u64 b, u64& out) noexcept {
    if (a != 0u && b > UINT64_MAX / a) {
        return false;
    }
    out = a * b;
    return true;
}

[[nodiscard]] constexpr bool CheckedMulAddU64(u64 a, u64 b, u64 c, u64& out) noexcept {
    u64 product = 0;
    if (!CheckedMulU64(a, b, product)) {
        return false;
    }
    return CheckedAddU64(product, c, out);
}

[[nodiscard]] constexpr bool CheckedAlignUpU64(u64 value, u64 alignment, u64& out) noexcept {
    if (!IsPow2U64(alignment)) {
        return false;
    }
    const u64 mask = alignment - 1u;
    if (value > UINT64_MAX - mask) {
        return false;
    }
    out = (value + mask) & ~mask;
    return true;
}

[[nodiscard]] constexpr bool CheckByteRangeU64(u64 capacity, u64 offset, u64 count) noexcept {
    if (offset > capacity) {
        return false;
    }
    return count <= capacity - offset;
}

[[nodiscard]] constexpr bool CheckTextureSubresourceBounds(u32 mipLevels, u32 arrayLayers,
                                                           const SubresourceRange& range) noexcept {
    if (mipLevels == 0u || arrayLayers == 0u || range.mipLevelCount == 0u || range.layerCount == 0u) {
        return false;
    }
    if (range.baseMipLevel >= mipLevels || range.mipLevelCount > mipLevels - range.baseMipLevel) {
        return false;
    }
    if (range.baseArrayLayer >= arrayLayers || range.layerCount > arrayLayers - range.baseArrayLayer) {
        return false;
    }
    return IsKnownTextureAspect(range.aspect);
}

[[nodiscard]] constexpr u32 CeilDivU32(u32 value, u32 divisor) noexcept {
    if (divisor == 0u || value == 0u) {
        return 0u;
    }
    return ((value - 1u) / divisor) + 1u;
}

[[nodiscard]] constexpr u64 CeilDivU64(u64 value, u64 divisor) noexcept {
    if (divisor == 0u || value == 0u) {
        return 0u;
    }
    return ((value - 1u) / divisor) + 1u;
}

static_assert(IsPow2U32(1u) && IsPow2U32(256u) && !IsPow2U32(0u) && !IsPow2U32(3u));
static_assert(IsPow2U64(1u) && IsPow2U64(UINT64_C(1) << 63) && !IsPow2U64(0u) && !IsPow2U64(6u));
static_assert(CheckByteRangeU64(64u, 44u, 20u));
static_assert(!CheckByteRangeU64(64u, 45u, 20u));
static_assert(!CheckByteRangeU64(64u, UINT64_MAX - 8u, 20u));
static_assert(CeilDivU32(65u, 64u) == 2u);
static_assert(CeilDivU32(64u, 64u) == 1u);
static_assert(CeilDivU32(130u, 64u) == 3u);
static_assert(CeilDivU32(UINT32_MAX, 1u) == UINT32_MAX);
static_assert(CeilDivU64(UINT64_MAX, 1u) == UINT64_MAX);
static_assert(CeilDivU64(65u, 64u) == 2u && CeilDivU64(0u, 64u) == 0u && CeilDivU64(64u, 0u) == 0u);

// Extended pipeline stage bitmask compatible with rhi::PipelineStage (bits 0..8)
// plus bit 9 for independent DrawIndirect argument consumption (particle-compute.md §1, §5).
enum class ComputeStageMask : u64 {
    None = 0,
    TopOfPipe = static_cast<u64>(PipelineStage::TopOfPipe),
    VertexInput = static_cast<u64>(PipelineStage::VertexInput),
    VertexShader = static_cast<u64>(PipelineStage::VertexShader),
    FragmentShader = static_cast<u64>(PipelineStage::FragmentShader),
    ColorAttachmentOutput = static_cast<u64>(PipelineStage::ColorAttachmentOutput),
    DepthStencilAttachment = static_cast<u64>(PipelineStage::DepthStencilAttachment),
    ComputeShader = static_cast<u64>(PipelineStage::ComputeShader),
    Transfer = static_cast<u64>(PipelineStage::Transfer),
    Host = static_cast<u64>(PipelineStage::Host),
    DrawIndirect = UINT64_C(1) << 9,
    AllCommands = static_cast<u64>(PipelineStage::AllCommands) | (UINT64_C(1) << 9),
};

inline constexpr u64 kAllComputeStageBits = static_cast<u64>(ComputeStageMask::AllCommands);

[[nodiscard]] constexpr ComputeStageMask operator|(ComputeStageMask a, ComputeStageMask b) noexcept {
    return static_cast<ComputeStageMask>(static_cast<u64>(a) | static_cast<u64>(b));
}
[[nodiscard]] constexpr ComputeStageMask operator&(ComputeStageMask a, ComputeStageMask b) noexcept {
    return static_cast<ComputeStageMask>(static_cast<u64>(a) & static_cast<u64>(b));
}
constexpr ComputeStageMask& operator|=(ComputeStageMask& a, ComputeStageMask b) noexcept {
    a = a | b;
    return a;
}
constexpr ComputeStageMask& operator&=(ComputeStageMask& a, ComputeStageMask b) noexcept {
    a = a & b;
    return a;
}
[[nodiscard]] constexpr bool HasStageMask(ComputeStageMask set, ComputeStageMask bit) noexcept {
    return (static_cast<u64>(set) & static_cast<u64>(bit)) != 0u;
}
[[nodiscard]] constexpr bool HasAllComputeStageMask(ComputeStageMask set, ComputeStageMask required) noexcept {
    const u64 req = static_cast<u64>(required);
    return req != 0u && (static_cast<u64>(set) & req) == req;
}
[[nodiscard]] constexpr bool IsValidComputeStageMask(ComputeStageMask mask) noexcept {
    return (static_cast<u64>(mask) & ~kAllComputeStageBits) == 0u;
}
[[nodiscard]] constexpr ComputeStageMask FromRhiStage(PipelineStage stage) noexcept {
    return static_cast<ComputeStageMask>(static_cast<u64>(stage));
}

// Extended access bitmask compatible with rhi::AccessFlags (bits 0..14)
// plus bit 15 for HostRead (async completion staging summary readback).
enum class ComputeAccessMask : u64 {
    None = 0,
    VertexBufferRead = static_cast<u64>(AccessFlags::VertexBufferRead),
    IndexBufferRead = static_cast<u64>(AccessFlags::IndexBufferRead),
    UniformRead = static_cast<u64>(AccessFlags::UniformRead),
    SampledTextureRead = static_cast<u64>(AccessFlags::SampledTextureRead),
    StorageRead = static_cast<u64>(AccessFlags::StorageRead),
    StorageWrite = static_cast<u64>(AccessFlags::StorageWrite),
    ColorAttachmentRead = static_cast<u64>(AccessFlags::ColorAttachmentRead),
    ColorAttachmentWrite = static_cast<u64>(AccessFlags::ColorAttachmentWrite),
    DepthStencilRead = static_cast<u64>(AccessFlags::DepthStencilRead),
    DepthStencilWrite = static_cast<u64>(AccessFlags::DepthStencilWrite),
    TransferRead = static_cast<u64>(AccessFlags::TransferRead),
    TransferWrite = static_cast<u64>(AccessFlags::TransferWrite),
    IndirectRead = static_cast<u64>(AccessFlags::IndirectRead),
    MemoryRead = static_cast<u64>(AccessFlags::MemoryRead),
    MemoryWrite = static_cast<u64>(AccessFlags::MemoryWrite),
    HostRead = UINT64_C(1) << 15,
};

[[nodiscard]] constexpr ComputeAccessMask operator|(ComputeAccessMask a, ComputeAccessMask b) noexcept {
    return static_cast<ComputeAccessMask>(static_cast<u64>(a) | static_cast<u64>(b));
}
[[nodiscard]] constexpr ComputeAccessMask operator&(ComputeAccessMask a, ComputeAccessMask b) noexcept {
    return static_cast<ComputeAccessMask>(static_cast<u64>(a) & static_cast<u64>(b));
}
constexpr ComputeAccessMask& operator|=(ComputeAccessMask& a, ComputeAccessMask b) noexcept {
    a = a | b;
    return a;
}
constexpr ComputeAccessMask& operator&=(ComputeAccessMask& a, ComputeAccessMask b) noexcept {
    a = a & b;
    return a;
}
[[nodiscard]] constexpr bool HasAccessMask(ComputeAccessMask set, ComputeAccessMask bit) noexcept {
    return (static_cast<u64>(set) & static_cast<u64>(bit)) != 0u;
}
[[nodiscard]] constexpr bool HasAllComputeAccessMask(ComputeAccessMask set, ComputeAccessMask required) noexcept {
    const u64 req = static_cast<u64>(required);
    return req != 0u && (static_cast<u64>(set) & req) == req;
}
[[nodiscard]] constexpr ComputeAccessMask AllComputeWriteAccess() noexcept {
    return ComputeAccessMask::StorageWrite | ComputeAccessMask::ColorAttachmentWrite |
           ComputeAccessMask::DepthStencilWrite | ComputeAccessMask::TransferWrite |
           ComputeAccessMask::MemoryWrite;
}
[[nodiscard]] constexpr ComputeAccessMask AllComputeReadAccess() noexcept {
    return ComputeAccessMask::VertexBufferRead | ComputeAccessMask::IndexBufferRead |
           ComputeAccessMask::UniformRead | ComputeAccessMask::SampledTextureRead |
           ComputeAccessMask::StorageRead | ComputeAccessMask::ColorAttachmentRead |
           ComputeAccessMask::DepthStencilRead | ComputeAccessMask::TransferRead |
           ComputeAccessMask::IndirectRead | ComputeAccessMask::MemoryRead | ComputeAccessMask::HostRead;
}
[[nodiscard]] constexpr ComputeAccessMask AllKnownComputeAccess() noexcept {
    return AllComputeReadAccess() | AllComputeWriteAccess();
}
inline constexpr u64 kAllComputeAccessBits = static_cast<u64>(AllKnownComputeAccess());

[[nodiscard]] constexpr bool IsWriteAccess(ComputeAccessMask access) noexcept {
    return (static_cast<u64>(access) & static_cast<u64>(AllComputeWriteAccess())) != 0u;
}
[[nodiscard]] constexpr bool IsValidComputeAccessMask(ComputeAccessMask mask) noexcept {
    return (static_cast<u64>(mask) & ~kAllComputeAccessBits) == 0u;
}
[[nodiscard]] constexpr ComputeAccessMask FromRhiAccess(AccessFlags access) noexcept {
    return static_cast<ComputeAccessMask>(static_cast<u64>(access));
}

// Compute-specific capability flags (aligned with P02/P08 manifest requiredCapabilities).
enum class ComputeCapabilityBits : u32 {
    None = 0u,
    Compute = 1u << 0,
    StorageBuffer = 1u << 1,
    StorageTexture = 1u << 2,
    IndirectIndexed = 1u << 3,
    Subgroup = 1u << 4,
};

[[nodiscard]] constexpr ComputeCapabilityBits operator|(ComputeCapabilityBits a, ComputeCapabilityBits b) noexcept {
    return static_cast<ComputeCapabilityBits>(static_cast<u32>(a) | static_cast<u32>(b));
}
[[nodiscard]] constexpr ComputeCapabilityBits operator&(ComputeCapabilityBits a, ComputeCapabilityBits b) noexcept {
    return static_cast<ComputeCapabilityBits>(static_cast<u32>(a) & static_cast<u32>(b));
}
constexpr ComputeCapabilityBits& operator|=(ComputeCapabilityBits& a, ComputeCapabilityBits b) noexcept {
    a = a | b;
    return a;
}
constexpr ComputeCapabilityBits& operator&=(ComputeCapabilityBits& a, ComputeCapabilityBits b) noexcept {
    a = a & b;
    return a;
}
[[nodiscard]] constexpr ComputeCapabilityBits AllComputeCapabilityBits() noexcept {
    return ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer |
           ComputeCapabilityBits::StorageTexture | ComputeCapabilityBits::IndirectIndexed |
           ComputeCapabilityBits::Subgroup;
}
inline constexpr u32 kAllComputeCapabilityBits = static_cast<u32>(AllComputeCapabilityBits());

[[nodiscard]] constexpr bool HasCapabilityBit(ComputeCapabilityBits set, ComputeCapabilityBits bit) noexcept {
    return (static_cast<u32>(set) & static_cast<u32>(bit)) != 0u;
}
[[nodiscard]] constexpr bool HasOnlyKnownComputeCapabilities(ComputeCapabilityBits bits) noexcept {
    return (static_cast<u32>(bits) & ~kAllComputeCapabilityBits) == 0u;
}

inline constexpr u32 kAllComputeShaderStageBits =
        static_cast<u32>(ShaderStage::Vertex) | static_cast<u32>(ShaderStage::Fragment) |
        static_cast<u32>(ShaderStage::Compute);

[[nodiscard]] constexpr bool HasOnlyKnownComputeShaderStages(ShaderStage stages) noexcept {
    return (static_cast<u32>(stages) & ~kAllComputeShaderStageBits) == 0u;
}

// Per-device, per-epoch compute capability profile (particle-compute.md §1).
// supportsDrawIndexedIndirect is probed independently and MUST NEVER be inferred
// from Feature::MultiDrawIndirect or Feature::IndirectDrawCount.
struct ComputeCapabilities {
    GraphicsProfile profile = GraphicsProfile::Invalid;
    BackendType backend = BackendType::Null;
    u32 deviceEpoch = 0;
    bool supportsComputeQueue = false;
    bool supportsSingleGraphicsComputeQueue = false;
    bool supportsStorageBuffer = false;
    bool supportsStorageTexture = false;
    bool supportsDrawIndexedIndirect = false;
    bool supportsSubgroup = false;
    u32 maxWorkgroupSizeX = 0;
    u32 maxWorkgroupSizeY = 0;
    u32 maxWorkgroupSizeZ = 0;
    u32 maxWorkgroupInvocations = 0;
    u32 maxSharedMemoryBytes = 0;
    u32 maxDispatchGroupsX = 0;
    u32 maxDispatchGroupsY = 0;
    u32 maxDispatchGroupsZ = 0;
    u32 maxComputeStorageWriteBuffers = 0;
    u32 maxComputeStorageReadBuffers = 0;
    u32 maxComputeStorageTextures = 0;
    u32 maxVertexStorageReadBuffers = 0;
    u64 maxStorageBufferBindingSize = 0;
    u32 minStorageBufferOffsetAlignment = 256;
    u32 maxDirectInstanceCount = 0;
};

[[nodiscard]] constexpr bool IsBaseNonComputeProfile(GraphicsProfile profile) noexcept {
    return profile == GraphicsProfile::WebWebGL2 || profile == GraphicsProfile::AndroidGLES3;
}

[[nodiscard]] constexpr ComputeCapabilities BuildComputeCapabilities(
        GraphicsProfile profile, const DeviceCaps& deviceCaps, u32 deviceEpoch,
        bool probedSingleDrawIndexedIndirect, u32 maxWorkgroupInvocations = 256u,
        u32 maxSharedMemoryBytes = 16384u, u32 maxDispatchGroups = 65535u,
        u32 maxComputeStorageWriteBuffers = 8u, u32 maxComputeStorageReadBuffers = 8u,
        u32 maxComputeStorageTextures = 4u, u32 maxVertexStorageReadBuffers = 4u,
        u32 maxDirectInstanceCount = 65536u) noexcept {
    ComputeCapabilities out{};
    out.profile = profile;
    out.backend = deviceCaps.backend;
    out.deviceEpoch = deviceEpoch;
    out.minStorageBufferOffsetAlignment = deviceCaps.limits.minStorageBufferOffsetAlignment;

    // WebGL2 and Android GLES3 base profiles never carry compute uses (particle-compute.md §1.4).
    if (IsBaseNonComputeProfile(profile) || deviceCaps.backend == BackendType::WebGL2) {
        return out;
    }

    const bool hasCompute = HasFeature(deviceCaps.features, Feature::Compute);
    const bool hasStorageBuf = HasFeature(deviceCaps.features, Feature::StorageBuffer);
    const bool hasStorageTex = HasFeature(deviceCaps.features, Feature::StorageTexture);
    if (!hasCompute) {
        return out;
    }

    out.supportsComputeQueue = true;
    out.supportsSingleGraphicsComputeQueue = true;
    out.supportsStorageBuffer = hasStorageBuf;
    out.supportsStorageTexture = hasStorageTex;
    // Deliberately ignore Feature::MultiDrawIndirect and Feature::IndirectDrawCount here:
    // single DrawIndexedIndirect MUST be probed explicitly.
    out.supportsDrawIndexedIndirect = probedSingleDrawIndexedIndirect;
    out.supportsSubgroup = HasFeature(deviceCaps.features, Feature::Subgroup);
    out.maxWorkgroupSizeX = deviceCaps.limits.maxComputeWorkgroupSizeX;
    out.maxWorkgroupSizeY = deviceCaps.limits.maxComputeWorkgroupSizeY;
    out.maxWorkgroupSizeZ = deviceCaps.limits.maxComputeWorkgroupSizeZ;
    out.maxWorkgroupInvocations = maxWorkgroupInvocations;
    out.maxSharedMemoryBytes = maxSharedMemoryBytes;
    out.maxDispatchGroupsX = maxDispatchGroups;
    out.maxDispatchGroupsY = maxDispatchGroups;
    out.maxDispatchGroupsZ = maxDispatchGroups;
    out.maxComputeStorageWriteBuffers = hasStorageBuf ? maxComputeStorageWriteBuffers : 0u;
    out.maxComputeStorageReadBuffers = hasStorageBuf ? maxComputeStorageReadBuffers : 0u;
    out.maxComputeStorageTextures = hasStorageTex ? maxComputeStorageTextures : 0u;
    out.maxVertexStorageReadBuffers = hasStorageBuf ? maxVertexStorageReadBuffers : 0u;
    out.maxStorageBufferBindingSize = deviceCaps.limits.maxStorageBufferBindingSize;
    out.maxDirectInstanceCount = maxDirectInstanceCount;
    return out;
}

struct ComputeEligibilityReport {
    bool directInstancedEligible = false;
    bool indirectIndexedEligible = false;
    ErrorCode rejectionCode = ErrorCode::Ok;
    const char* rejectionReason = "";
};

[[nodiscard]] constexpr ComputeEligibilityReport EvaluateComputeEligibility(
        const ComputeCapabilities& caps, u32 requiredWorkgroupX, u32 requiredWorkgroupY,
        u32 requiredWorkgroupZ, u32 requiredSharedMemoryBytes, u32 requiredStorageWriteBuffers,
        u32 requiredVertexStorageReadBuffers, u64 requiredStorageRangeBytes) noexcept {
    ComputeEligibilityReport report{};
    if (caps.deviceEpoch == 0u) {
        report.rejectionCode = ErrorCode::InvalidState;
        report.rejectionReason = "compute capability record has invalid device epoch";
        return report;
    }
    if (IsBaseNonComputeProfile(caps.profile) || caps.backend == BackendType::WebGL2) {
        report.rejectionCode = ErrorCode::UnsupportedPlatform;
        report.rejectionReason = "WebGL2 and GLES3 base profiles do not support compute";
        return report;
    }
    if (!caps.supportsComputeQueue || !caps.supportsSingleGraphicsComputeQueue || !caps.supportsStorageBuffer) {
        report.rejectionCode = ErrorCode::UnsupportedPlatform;
        report.rejectionReason = "device lacks required compute queue or storage buffer support";
        return report;
    }
    if (requiredWorkgroupX == 0u || requiredWorkgroupY == 0u || requiredWorkgroupZ == 0u) {
        report.rejectionCode = ErrorCode::InvalidArgument;
        report.rejectionReason = "workgroup dimensions must be non-zero";
        return report;
    }
    u64 invocationsXY = 0;
    u64 invocationsTotal = 0;
    if (!CheckedMulU64(requiredWorkgroupX, requiredWorkgroupY, invocationsXY) ||
        !CheckedMulU64(invocationsXY, requiredWorkgroupZ, invocationsTotal)) {
        report.rejectionCode = ErrorCode::SizeOverflow;
        report.rejectionReason = "workgroup invocation count overflow";
        return report;
    }
    if (requiredWorkgroupX > caps.maxWorkgroupSizeX || requiredWorkgroupY > caps.maxWorkgroupSizeY ||
        requiredWorkgroupZ > caps.maxWorkgroupSizeZ || invocationsTotal > caps.maxWorkgroupInvocations) {
        report.rejectionCode = ErrorCode::OutOfCapacity;
        report.rejectionReason = "workgroup dimensions exceed device limits";
        return report;
    }
    if (requiredSharedMemoryBytes > caps.maxSharedMemoryBytes) {
        report.rejectionCode = ErrorCode::OutOfCapacity;
        report.rejectionReason = "shared memory requirement exceeds device limit";
        return report;
    }
    if (requiredStorageWriteBuffers > caps.maxComputeStorageWriteBuffers ||
        requiredVertexStorageReadBuffers > caps.maxVertexStorageReadBuffers) {
        report.rejectionCode = ErrorCode::OutOfCapacity;
        report.rejectionReason = "storage binding count exceeds device limits";
        return report;
    }
    if (requiredStorageRangeBytes > caps.maxStorageBufferBindingSize) {
        report.rejectionCode = ErrorCode::OutOfCapacity;
        report.rejectionReason = "storage binding range exceeds maxStorageBufferBindingSize";
        return report;
    }
    if (caps.maxDirectInstanceCount == 0u) {
        report.rejectionCode = ErrorCode::UnsupportedPlatform;
        report.rejectionReason = "device reports zero maxDirectInstanceCount";
        return report;
    }

    report.directInstancedEligible = true;
    report.indirectIndexedEligible = caps.supportsDrawIndexedIndirect;
    return report;
}

// Compute pipeline handle (same generational handle layout as rhi::Handle<Tag>).
struct ComputePipelineTag {};
using ComputePipelineHandle = Handle<ComputePipelineTag>;

enum class ComputeAccessMode : u8 {
    ReadOnly = 0,
    WriteOnly = 1,
    ReadWrite = 2,
};

[[nodiscard]] constexpr bool IsKnownComputeAccessMode(ComputeAccessMode mode) noexcept {
    return static_cast<u8>(mode) <= static_cast<u8>(ComputeAccessMode::ReadWrite);
}

[[nodiscard]] constexpr bool AccessModeAllowsRead(ComputeAccessMode mode) noexcept {
    return mode == ComputeAccessMode::ReadOnly || mode == ComputeAccessMode::ReadWrite;
}

[[nodiscard]] constexpr bool AccessModeAllowsWrite(ComputeAccessMode mode) noexcept {
    return mode == ComputeAccessMode::WriteOnly || mode == ComputeAccessMode::ReadWrite;
}

// Storage buffer access descriptor for compute dispatches and vertex storage reads.
struct StorageBufferAccessDesc {
    BufferHandle buffer{};
    u64 byteOffset = 0;
    u64 byteSize = 0;
    u32 elementStride = 0;
    u32 elementCount = 0;
    u32 requiredAlignment = 4;
    ComputeAccessMode access = ComputeAccessMode::ReadOnly;
    ShaderStage stages = ShaderStage::Compute;
    u64 contentVersion = 0;
};

// Storage texture access descriptor for compute read/write or curve texture sampling.
struct StorageTextureAccessDesc {
    TextureHandle texture{};
    TextureViewHandle view{};
    Format format = Format::Undefined;
    SubresourceRange range{};
    ComputeAccessMode access = ComputeAccessMode::ReadOnly;
    ShaderStage stages = ShaderStage::Compute;
    ResourceLayout layout = ResourceLayout::General;
    u64 contentVersion = 0;
};

// Compute barrier descriptor supporting extended ComputeStageMask (with DrawIndirect)
// and ComputeAccessMask (with HostRead).
struct ComputeBarrier {
    ResourceKind kind = ResourceKind::Buffer;
    u64 handle = 0;
    u64 bufferOffset = 0;
    u64 bufferSize = 0;
    SubresourceRange textureRange{};
    ComputeStageMask srcStageMask = ComputeStageMask::None;
    ComputeStageMask dstStageMask = ComputeStageMask::None;
    ComputeAccessMask srcAccessMask = ComputeAccessMask::None;
    ComputeAccessMask dstAccessMask = ComputeAccessMask::None;
    ResourceLayout oldLayout = ResourceLayout::Undefined;
    ResourceLayout newLayout = ResourceLayout::Undefined;
};

[[nodiscard]] constexpr ComputeBarrier MakeComputeBufferBarrier(
        BufferHandle buffer, u64 offset, u64 sizeBytes, ComputeStageMask srcStage, ComputeAccessMask srcAccess,
        ComputeStageMask dstStage, ComputeAccessMask dstAccess) noexcept {
    ComputeBarrier b{};
    b.kind = ResourceKind::Buffer;
    b.handle = buffer.value;
    b.bufferOffset = offset;
    b.bufferSize = sizeBytes;
    b.srcStageMask = srcStage;
    b.dstStageMask = dstStage;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    return b;
}

[[nodiscard]] constexpr ComputeBarrier MakeComputeTextureBarrier(
        TextureHandle texture, const SubresourceRange& range, ComputeStageMask srcStage, ComputeAccessMask srcAccess,
        ResourceLayout oldLayout, ComputeStageMask dstStage, ComputeAccessMask dstAccess,
        ResourceLayout newLayout) noexcept {
    ComputeBarrier b{};
    b.kind = ResourceKind::Texture;
    b.handle = texture.value;
    b.textureRange = range;
    b.srcStageMask = srcStage;
    b.dstStageMask = dstStage;
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    return b;
}

// Single DrawIndexedIndirect argument payload (5 x 32-bit words = 20 bytes, particle-compute.md §5).
// First version requires baseVertex == 0 and firstInstance == 0.
struct DrawIndexedIndirectArgs {
    u32 indexCount = 0;
    u32 instanceCount = 0;
    u32 firstIndex = 0;
    i32 baseVertex = 0;
    u32 firstInstance = 0;
};
static_assert(sizeof(DrawIndexedIndirectArgs) == kDrawIndexedIndirectArgsSize,
              "DrawIndexedIndirectArgs must be exactly 20 bytes");
static_assert(alignof(DrawIndexedIndirectArgs) == 4u, "DrawIndexedIndirectArgs must be 4-byte aligned");
static_assert(std::is_trivially_copyable_v<DrawIndexedIndirectArgs>,
              "DrawIndexedIndirectArgs must be trivially copyable");
static_assert(std::is_standard_layout_v<DrawIndexedIndirectArgs>,
              "DrawIndexedIndirectArgs must be standard layout");
static_assert(offsetof(DrawIndexedIndirectArgs, indexCount) == 0u, "DrawIndexedIndirectArgs::indexCount offset");
static_assert(offsetof(DrawIndexedIndirectArgs, instanceCount) == 4u, "DrawIndexedIndirectArgs::instanceCount offset");
static_assert(offsetof(DrawIndexedIndirectArgs, firstIndex) == 8u, "DrawIndexedIndirectArgs::firstIndex offset");
static_assert(offsetof(DrawIndexedIndirectArgs, baseVertex) == 12u, "DrawIndexedIndirectArgs::baseVertex offset");
static_assert(offsetof(DrawIndexedIndirectArgs, firstInstance) == 16u,
              "DrawIndexedIndirectArgs::firstInstance offset");

// Direct instanced draw descriptor (particle-compute.md §5).
// VS checks instanceId < validCount from visibleCountBuffer BEFORE indexing visible/state buffers.
struct DirectInstancedDrawDesc {
    u32 indexCount = 0;
    u32 maxInstanceCapacity = 0;
    u32 firstIndex = 0;
    i32 baseVertex = 0;
    u32 firstInstance = 0;
    BufferHandle visibleCountBuffer{};
    u64 visibleCountOffset = 0;
    BufferHandle stateBuffer{};
    u64 stateOffset = 0;
    u64 stateSize = 0;
    BufferHandle visibleIndexBuffer{};
    u64 visibleIndexOffset = 0;
    u64 visibleIndexSize = 0;
    Digest256 outputLayoutDigest{};
};

// Single indirect indexed draw descriptor (particle-compute.md §5).
struct SingleIndirectDrawDesc {
    BufferHandle indirectBuffer{};
    u64 indirectOffset = 0;
    u32 expectedIndexCount = 0;
    u32 maxVisibleCapacity = 0;
    BufferHandle stateBuffer{};
    u64 stateOffset = 0;
    u64 stateSize = 0;
    BufferHandle visibleIndexBuffer{};
    u64 visibleIndexOffset = 0;
    u64 visibleIndexSize = 0;
    Digest256 outputLayoutDigest{};
};

// SoA particle page layout calculator using checked 64-bit arithmetic (particle-compute.md §3).
struct ComputeSoAPageLayout {
    u32 capacity = 0;
    bool hasCustom1 = false;
    bool hasCustom2 = false;
    u64 headerBytes = 64u;
    u64 positionOffset = 0;
    u64 velocityOffset = 0;
    u64 lifetimeOffset = 0;
    u64 birthSeqOffset = 0;
    u64 rotationOffset = 0;
    u64 sizeOffset = 0;
    u64 colorOffset = 0;
    u64 birthStepOffset = 0;
    u64 custom1Offset = 0;
    u64 custom2Offset = 0;
    u64 rawPageBytes = 0;
    u64 alignedPageStride = 0;
};

[[nodiscard]] inline Result<ComputeSoAPageLayout> BuildComputeSoAPageLayout(
        u32 capacity, bool hasCustom1, bool hasCustom2, u64 pageAlignment = 256u) noexcept {
    if (capacity == 0u || pageAlignment == 0u || (pageAlignment & (pageAlignment - 1u)) != 0u) {
        return Result<ComputeSoAPageLayout>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("invalid SoA page capacity or alignment"), 1});
    }
    ComputeSoAPageLayout layout{};
    layout.capacity = capacity;
    layout.hasCustom1 = hasCustom1;
    layout.hasCustom2 = hasCustom2;
    u64 cursor = layout.headerBytes;

    auto addColumn = [&](u64 bytesPerElement, u64& outOffset) noexcept -> bool {
        u64 colBytes = 0;
        u64 nextCursor = 0;
        if (!CheckedMulU64(capacity, bytesPerElement, colBytes) || !CheckedAddU64(cursor, colBytes, nextCursor)) {
            return false;
        }
        outOffset = cursor;
        cursor = nextCursor;
        return true;
    };

    if (!addColumn(8u, layout.positionOffset) ||   // f32x2
        !addColumn(8u, layout.velocityOffset) ||   // f32x2
        !addColumn(8u, layout.lifetimeOffset) ||   // f32 + u32
        !addColumn(8u, layout.birthSeqOffset) ||   // u32x2
        !addColumn(8u, layout.rotationOffset) ||   // f32x2
        !addColumn(8u, layout.sizeOffset) ||       // f32x2
        !addColumn(4u, layout.colorOffset) ||      // RGBA8
        !addColumn(8u, layout.birthStepOffset)) {  // u32x2
        return Result<ComputeSoAPageLayout>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute"),
                      StringView("SoA base column byte size overflow"), 2});
    }
    if (hasCustom1 && !addColumn(16u, layout.custom1Offset)) {
        return Result<ComputeSoAPageLayout>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute"),
                      StringView("SoA custom1 column byte size overflow"), 3});
    }
    if (hasCustom2 && !addColumn(16u, layout.custom2Offset)) {
        return Result<ComputeSoAPageLayout>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute"),
                      StringView("SoA custom2 column byte size overflow"), 4});
    }
    layout.rawPageBytes = cursor;
    if (!CheckedAlignUpU64(cursor, pageAlignment, layout.alignedPageStride)) {
        return Result<ComputeSoAPageLayout>::Failure(
                Error{ErrorCode::SizeOverflow, StringView("RHI.Compute"),
                      StringView("SoA aligned page stride overflow"), 5});
    }
    return Result<ComputeSoAPageLayout>::Success(layout);
}

// Descriptor validation helpers.
[[nodiscard]] inline Result<void> ValidateStorageBufferAccess(
        const StorageBufferAccessDesc& desc, const NormalizedBufferDesc& bufferDesc,
        const ComputeCapabilities& caps) noexcept {
    if (!desc.buffer.IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.Compute"),
                      StringView("storage buffer handle is invalid"), 1});
    }
    if (caps.deviceEpoch != 0u && desc.buffer.DeviceEpoch() != caps.deviceEpoch) {
        return Result<void>::Failure(
                Error{ErrorCode::CrossContext, StringView("RHI.Compute"),
                      StringView("storage buffer belongs to a different device epoch"), 2});
    }
    if (!HasUsage(bufferDesc.usage, BufferUsage::Storage)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute"),
                      StringView("buffer lacks BufferUsage::Storage"), 3});
    }
    if (!IsKnownComputeAccessMode(desc.access)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("storage buffer access declares invalid ComputeAccessMode"), 4});
    }
    if (desc.stages == ShaderStage::None || !HasOnlyKnownComputeShaderStages(desc.stages)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("storage buffer access declares no or invalid shader stages"), 4});
    }
    // Storage write access is strictly compute-only (particle-compute.md §2, P02 #42).
    if (AccessModeAllowsWrite(desc.access) &&
        (HasStage(desc.stages, ShaderStage::Vertex) || HasStage(desc.stages, ShaderStage::Fragment))) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("writable storage buffer cannot be bound to vertex or fragment stages"), 5});
    }
    const u32 minAlign = caps.minStorageBufferOffsetAlignment != 0u ? caps.minStorageBufferOffsetAlignment : 4u;
    if (!IsPow2U32(minAlign) || (desc.requiredAlignment != 0u && !IsPow2U32(desc.requiredAlignment))) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidAlignment, StringView("RHI.Compute"),
                      StringView("storage buffer alignment requirement must be a power of two"), 6});
    }
    const u32 effectiveAlign = desc.requiredAlignment > minAlign ? desc.requiredAlignment : minAlign;
    if ((desc.byteOffset % effectiveAlign) != 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidAlignment, StringView("RHI.Compute"),
                      StringView("storage buffer byte offset violates alignment requirement"), 6});
    }
    if (desc.byteSize == 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("storage buffer access byteSize must be non-zero"), 7});
    }
    if (!CheckByteRangeU64(bufferDesc.size, desc.byteOffset, desc.byteSize)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("storage buffer access range exceeds buffer size"), 8});
    }
    if (caps.maxStorageBufferBindingSize != 0u && desc.byteSize > caps.maxStorageBufferBindingSize) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("storage buffer binding exceeds maxStorageBufferBindingSize"), 9});
    }
    if (desc.elementStride != 0u) {
        if (desc.elementCount > 0u) {
            u64 minBytes = 0;
            if (!CheckedMulU64(desc.elementStride, desc.elementCount, minBytes)) {
                return Result<void>::Failure(
                        Error{ErrorCode::SizeOverflow, StringView("RHI.Compute"),
                              StringView("storage element count * stride overflow"), 10});
            }
            if (minBytes > desc.byteSize) {
                return Result<void>::Failure(
                        Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                              StringView("storage buffer byteSize smaller than elementCount * elementStride"), 11});
            }
        }
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ValidateStorageTextureAccess(
        const StorageTextureAccessDesc& desc, const NormalizedTextureDesc& textureDesc,
        const FormatCapabilities& formatCaps, const ComputeCapabilities& caps) noexcept {
    if (!desc.texture.IsValid() || !desc.view.IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.Compute"),
                      StringView("storage texture or view handle is invalid"), 1});
    }
    if (caps.deviceEpoch != 0u &&
        (desc.texture.DeviceEpoch() != caps.deviceEpoch || desc.view.DeviceEpoch() != caps.deviceEpoch)) {
        return Result<void>::Failure(
                Error{ErrorCode::CrossContext, StringView("RHI.Compute"),
                      StringView("storage texture belongs to a different device epoch"), 2});
    }
    if (!caps.supportsStorageTexture) {
        return Result<void>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Compute"),
                      StringView("device does not support storage textures"), 3});
    }
    if (!HasUsage(textureDesc.usage, TextureUsage::Storage)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute"),
                      StringView("texture lacks TextureUsage::Storage"), 4});
    }
    if (formatCaps.status != CapabilityStatus::Supported || !formatCaps.storage) {
        return Result<void>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Compute"),
                      StringView("texture format does not support storage access"), 5});
    }
    if (desc.format != Format::Undefined && desc.format != textureDesc.format) {
        return Result<void>::Failure(
                Error{ErrorCode::IncompatibleContent, StringView("RHI.Compute"),
                      StringView("storage texture access format does not match texture format"), 6});
    }
    if (!IsKnownComputeAccessMode(desc.access)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("storage texture access declares invalid ComputeAccessMode"), 7});
    }
    if (desc.stages == ShaderStage::None || !HasOnlyKnownComputeShaderStages(desc.stages)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("storage texture access declares no or invalid shader stages"), 7});
    }
    if (AccessModeAllowsWrite(desc.access) &&
        (HasStage(desc.stages, ShaderStage::Vertex) || HasStage(desc.stages, ShaderStage::Fragment))) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("writable storage texture cannot be bound to vertex or fragment stages"), 7});
    }
    if (desc.layout != ResourceLayout::General) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("storage texture access requires ResourceLayout::General"), 8});
    }
    if (!CheckTextureSubresourceBounds(textureDesc.mipLevels, textureDesc.arrayLayers, desc.range)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("storage texture subresource range exceeds texture dimensions"), 9});
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ValidateDirectInstancedDraw(
        const DirectInstancedDrawDesc& desc, const NormalizedBufferDesc& countBufDesc,
        const NormalizedBufferDesc& stateBufDesc, const NormalizedBufferDesc& visibleBufDesc,
        const ComputeCapabilities& caps) noexcept {
    if (desc.indexCount == 0u || desc.maxInstanceCapacity == 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("direct instanced draw requires non-zero indexCount and maxInstanceCapacity"), 1});
    }
    if (desc.baseVertex != 0 || desc.firstInstance != 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("v1 compute direct draw requires baseVertex == 0 and firstInstance == 0"), 2});
    }
    if (caps.maxDirectInstanceCount != 0u && desc.maxInstanceCapacity > caps.maxDirectInstanceCount) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("direct draw maxInstanceCapacity exceeds device limit"), 3});
    }
    if (!desc.visibleCountBuffer.IsValid() || !desc.stateBuffer.IsValid() || !desc.visibleIndexBuffer.IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.Compute"),
                      StringView("direct draw references an invalid buffer handle"), 4});
    }
    if (caps.deviceEpoch != 0u &&
        (desc.visibleCountBuffer.DeviceEpoch() != caps.deviceEpoch ||
         desc.stateBuffer.DeviceEpoch() != caps.deviceEpoch ||
         desc.visibleIndexBuffer.DeviceEpoch() != caps.deviceEpoch)) {
        return Result<void>::Failure(
                Error{ErrorCode::CrossContext, StringView("RHI.Compute"),
                      StringView("direct draw buffer belongs to a different device epoch"), 5});
    }
    if (!HasUsage(countBufDesc.usage, BufferUsage::Storage) ||
        !HasUsage(stateBufDesc.usage, BufferUsage::Storage) ||
        !HasUsage(visibleBufDesc.usage, BufferUsage::Storage)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute"),
                      StringView("direct draw buffers must declare BufferUsage::Storage"), 6});
    }
    if ((desc.visibleCountOffset % 4u) != 0u || !CheckByteRangeU64(countBufDesc.size, desc.visibleCountOffset, 4u)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("direct draw visibleCountBuffer range is misaligned or out of bounds"), 7});
    }
    if (desc.stateSize == 0u || !CheckByteRangeU64(stateBufDesc.size, desc.stateOffset, desc.stateSize)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("direct draw stateBuffer range is out of bounds"), 8});
    }
    u64 requiredVisibleBytes = 0;
    if (!CheckedMulU64(desc.maxInstanceCapacity, 4u, requiredVisibleBytes) || desc.visibleIndexSize < requiredVisibleBytes ||
        !CheckByteRangeU64(visibleBufDesc.size, desc.visibleIndexOffset, desc.visibleIndexSize)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("direct draw visibleIndexBuffer range is too small or out of bounds"), 9});
    }
    if (desc.outputLayoutDigest.IsZero()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("direct draw requires non-zero outputLayoutDigest"), 10});
    }
    return Result<void>::Success();
}

[[nodiscard]] inline Result<void> ValidateSingleIndirectDraw(
        const SingleIndirectDrawDesc& desc, const NormalizedBufferDesc& indirectBufDesc,
        const NormalizedBufferDesc& stateBufDesc, const NormalizedBufferDesc& visibleBufDesc,
        const ComputeCapabilities& caps) noexcept {
    if (!caps.supportsDrawIndexedIndirect) {
        return Result<void>::Failure(
                Error{ErrorCode::UnsupportedPlatform, StringView("RHI.Compute"),
                      StringView("device does not support single DrawIndexedIndirect"), 1});
    }
    if (desc.expectedIndexCount == 0u || desc.maxVisibleCapacity == 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("single indirect draw requires non-zero expectedIndexCount and maxVisibleCapacity"), 2});
    }
    if (!desc.indirectBuffer.IsValid() || !desc.stateBuffer.IsValid() || !desc.visibleIndexBuffer.IsValid()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.Compute"),
                      StringView("single indirect draw references an invalid buffer handle"), 3});
    }
    if (caps.deviceEpoch != 0u &&
        (desc.indirectBuffer.DeviceEpoch() != caps.deviceEpoch ||
         desc.stateBuffer.DeviceEpoch() != caps.deviceEpoch ||
         desc.visibleIndexBuffer.DeviceEpoch() != caps.deviceEpoch)) {
        return Result<void>::Failure(
                Error{ErrorCode::CrossContext, StringView("RHI.Compute"),
                      StringView("single indirect draw buffer belongs to a different device epoch"), 4});
    }
    if (!HasUsage(indirectBufDesc.usage, BufferUsage::Indirect)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute"),
                      StringView("indirect buffer lacks BufferUsage::Indirect"), 5});
    }
    if ((desc.indirectOffset % kIndirectArgsAlignment) != 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidAlignment, StringView("RHI.Compute"),
                      StringView("indirectOffset must be 4-byte aligned"), 6});
    }
    if (!CheckByteRangeU64(indirectBufDesc.size, desc.indirectOffset, kDrawIndexedIndirectArgsSize)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("indirect argument 20-byte range exceeds indirect buffer size"), 7});
    }
    if (!HasUsage(stateBufDesc.usage, BufferUsage::Storage) ||
        !HasUsage(visibleBufDesc.usage, BufferUsage::Storage)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidState, StringView("RHI.Compute"),
                      StringView("single indirect draw state/visible buffers must declare BufferUsage::Storage"), 8});
    }
    if (desc.stateSize == 0u || !CheckByteRangeU64(stateBufDesc.size, desc.stateOffset, desc.stateSize)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("single indirect draw stateBuffer range exceeds buffer size"), 9});
    }
    u64 requiredVisibleBytes = 0;
    if (!CheckedMulU64(desc.maxVisibleCapacity, 4u, requiredVisibleBytes) || desc.visibleIndexSize < requiredVisibleBytes ||
        !CheckByteRangeU64(visibleBufDesc.size, desc.visibleIndexOffset, desc.visibleIndexSize)) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("single indirect draw visibleIndexBuffer range is too small or out of bounds"), 10});
    }
    if (desc.outputLayoutDigest.IsZero()) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("single indirect draw requires non-zero outputLayoutDigest"), 11});
    }
    return Result<void>::Success();
}

// Validates a materialized 20-byte DrawIndexedIndirectArgs record against v1 invariants.
[[nodiscard]] inline Result<void> ValidateDrawIndexedIndirectArgs(
        const DrawIndexedIndirectArgs& args, u32 expectedIndexCount, u32 maxVisibleCapacity) noexcept {
    if (args.baseVertex != 0 || args.firstInstance != 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("v1 indirect args require baseVertex == 0 and firstInstance == 0"), 1});
    }
    if (args.indexCount != expectedIndexCount) {
        return Result<void>::Failure(
                Error{ErrorCode::IncompatibleContent, StringView("RHI.Compute"),
                      StringView("indirect args indexCount does not match fixed geometry"), 2});
    }
    if (args.instanceCount > maxVisibleCapacity) {
        return Result<void>::Failure(
                Error{ErrorCode::OutOfCapacity, StringView("RHI.Compute"),
                      StringView("indirect args instanceCount exceeds visible buffer capacity"), 3});
    }
    return Result<void>::Success();
}

// Helper for compute-side clamping of visible instance count into a fresh DrawIndexedIndirectArgs.
// Guarantees zero visible writes explicit 0 (never reuses stale non-zero frame value) and reports overflow.
[[nodiscard]] constexpr DrawIndexedIndirectArgs BuildClampedIndirectArgs(
        u32 indexCount, u32 rawVisibleCount, u32 maxVisibleCapacity, u32& outOverflowCount) noexcept {
    DrawIndexedIndirectArgs args{};
    args.indexCount = indexCount;
    args.firstIndex = 0u;
    args.baseVertex = 0;
    args.firstInstance = 0u;
    if (rawVisibleCount > maxVisibleCapacity) {
        args.instanceCount = maxVisibleCapacity;
        outOverflowCount = rawVisibleCount - maxVisibleCapacity;
    } else {
        args.instanceCount = rawVisibleCount;
        outOverflowCount = 0u;
    }
    return args;
}

[[nodiscard]] inline Result<void> ValidateComputeBarrier(const ComputeBarrier& barrier) noexcept {
    if (barrier.handle == 0u) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidHandle, StringView("RHI.Compute"),
                      StringView("compute barrier has null resource handle"), 1});
    }
    if (barrier.kind != ResourceKind::Buffer && barrier.kind != ResourceKind::Texture) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("compute barrier resource kind must be Buffer or Texture"), 1});
    }
    if (barrier.srcStageMask == ComputeStageMask::None || barrier.dstStageMask == ComputeStageMask::None ||
        barrier.srcAccessMask == ComputeAccessMask::None || barrier.dstAccessMask == ComputeAccessMask::None ||
        !IsValidComputeStageMask(barrier.srcStageMask) || !IsValidComputeStageMask(barrier.dstStageMask) ||
        !IsValidComputeAccessMask(barrier.srcAccessMask) || !IsValidComputeAccessMask(barrier.dstAccessMask)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("compute barrier requires valid non-empty src/dst stages and access masks"), 2});
    }
    if (!IsKnownResourceLayout(barrier.oldLayout) || !IsKnownResourceLayout(barrier.newLayout)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("compute barrier references unknown resource layout"), 3});
    }
    if (barrier.kind == ResourceKind::Buffer) {
        if (barrier.bufferSize != 0u && barrier.bufferOffset > UINT64_MAX - barrier.bufferSize) {
            return Result<void>::Failure(
                    Error{ErrorCode::SizeOverflow, StringView("RHI.Compute"),
                          StringView("buffer compute barrier offset + size overflows u64"), 3});
        }
    } else {
        if (barrier.newLayout == ResourceLayout::Undefined) {
            return Result<void>::Failure(
                    Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                          StringView("texture compute barrier requires a valid newLayout"), 3});
        }
        if (!IsKnownTextureAspect(barrier.textureRange.aspect) ||
            !HasValidTextureSubresourceRange(barrier.textureRange.baseMipLevel, barrier.textureRange.mipLevelCount,
                                             barrier.textureRange.baseArrayLayer, barrier.textureRange.layerCount)) {
            return Result<void>::Failure(
                    Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                          StringView("texture compute barrier has invalid subresource range or aspect"), 3});
        }
    }
    if (HasAccessMask(barrier.dstAccessMask, ComputeAccessMask::IndirectRead) &&
        !HasStageMask(barrier.dstStageMask, ComputeStageMask::DrawIndirect)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("IndirectRead barrier must include ComputeStageMask::DrawIndirect"), 4});
    }
    if (HasAccessMask(barrier.dstAccessMask, ComputeAccessMask::HostRead) &&
        !HasStageMask(barrier.dstStageMask, ComputeStageMask::Host)) {
        return Result<void>::Failure(
                Error{ErrorCode::InvalidArgument, StringView("RHI.Compute"),
                      StringView("HostRead barrier must include ComputeStageMask::Host"), 5});
    }
    return Result<void>::Success();
}

// ABI / layout and bitmask parity invariants.
static_assert(sizeof(ComputePipelineHandle) == sizeof(u64) && alignof(ComputePipelineHandle) == alignof(u64),
              "ComputePipelineHandle must remain packed 64-bit handle");
static_assert(std::is_trivially_copyable_v<ComputePipelineHandle> && std::is_standard_layout_v<ComputePipelineHandle>,
              "ComputePipelineHandle must remain trivially copyable and standard layout");
static_assert(sizeof(ComputeStageMask) == sizeof(u64) &&
                      std::is_same_v<std::underlying_type_t<ComputeStageMask>, u64>,
              "ComputeStageMask must remain 64-bit");
static_assert(kAllComputeStageBits == kAllPipelineStageBits,
              "ComputeStageMask::AllCommands must match PipelineStage::AllCommands");
static_assert(sizeof(ComputeAccessMask) == sizeof(u64) &&
                      std::is_same_v<std::underlying_type_t<ComputeAccessMask>, u64>,
              "ComputeAccessMask must remain 64-bit");
static_assert((AllComputeReadAccess() & AllComputeWriteAccess()) == ComputeAccessMask::None,
              "Compute read and write access bits must be disjoint");
static_assert(kAllComputeAccessBits == kAllAccessFlagBits,
              "AllKnownComputeAccess must match AccessFlags bit layout");
static_assert(sizeof(ComputeCapabilityBits) == sizeof(u32) &&
                      std::is_same_v<std::underlying_type_t<ComputeCapabilityBits>, u32>,
              "ComputeCapabilityBits must remain 32-bit");
static_assert(kAllComputeCapabilityBits == ((1u << 5) - 1u), "ComputeCapabilityBits must cover bits 0..4");
static_assert(sizeof(ComputeAccessMode) == sizeof(u8) &&
                      std::is_same_v<std::underlying_type_t<ComputeAccessMode>, u8>,
              "ComputeAccessMode must remain 8-bit");
static_assert(std::is_trivially_copyable_v<ComputeCapabilities> && std::is_standard_layout_v<ComputeCapabilities>,
              "ComputeCapabilities must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<StorageBufferAccessDesc> &&
                      std::is_standard_layout_v<StorageBufferAccessDesc>,
              "StorageBufferAccessDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<StorageTextureAccessDesc> &&
                      std::is_standard_layout_v<StorageTextureAccessDesc>,
              "StorageTextureAccessDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<ComputeBarrier> && std::is_standard_layout_v<ComputeBarrier>,
              "ComputeBarrier must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<DirectInstancedDrawDesc> &&
                      std::is_standard_layout_v<DirectInstancedDrawDesc>,
              "DirectInstancedDrawDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<SingleIndirectDrawDesc> &&
                      std::is_standard_layout_v<SingleIndirectDrawDesc>,
              "SingleIndirectDrawDesc must remain trivially copyable and standard layout");
static_assert(std::is_trivially_copyable_v<ComputeSoAPageLayout> && std::is_standard_layout_v<ComputeSoAPageLayout>,
              "ComputeSoAPageLayout must remain trivially copyable and standard layout");

static_assert(IsValidComputeStageMask(ComputeStageMask::AllCommands));
static_assert(!IsValidComputeStageMask(static_cast<ComputeStageMask>(UINT64_C(1) << 10)));
static_assert(IsValidComputeAccessMask(AllKnownComputeAccess()));
static_assert(!IsValidComputeAccessMask(static_cast<ComputeAccessMask>(UINT64_C(1) << 16)));
static_assert(HasOnlyKnownComputeCapabilities(AllComputeCapabilityBits()));
static_assert(!HasOnlyKnownComputeCapabilities(static_cast<ComputeCapabilityBits>(1u << 5)));
static_assert(IsKnownComputeAccessMode(ComputeAccessMode::ReadOnly) &&
              IsKnownComputeAccessMode(ComputeAccessMode::ReadWrite) &&
              !IsKnownComputeAccessMode(static_cast<ComputeAccessMode>(3u)));
static_assert(HasOnlyKnownComputeShaderStages(ShaderStage::Vertex | ShaderStage::Fragment | ShaderStage::Compute));
static_assert(!HasOnlyKnownComputeShaderStages(static_cast<ShaderStage>(1u << 3)));

} // namespace nova::rhi::compute
