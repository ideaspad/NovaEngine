#pragma once

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "sync/resource_state.hpp"

namespace nova::rhi {

// Merges compatible barriers while preserving conflicting write / layout
// transitions as separate entries. Compatibility requires identical masks and
// layout transitions, plus adjacent/overlapping subresource or byte ranges on
// the same resource.
class BarrierCompiler {
public:
    [[nodiscard]] static bool CanMerge(const Barrier& a, const Barrier& b) noexcept;
    [[nodiscard]] static bool Conflicts(const Barrier& a, const Barrier& b) noexcept;
    [[nodiscard]] static Result<void> Merge(Span<const Barrier> input, Array<Barrier>& out) noexcept;
    [[nodiscard]] static Result<void> Merge(Span<const Barrier> input, detail::PodVec<Barrier>& out) noexcept;
    [[nodiscard]] static bool TryMergeInto(Barrier& target, const Barrier& incoming) noexcept;
};

[[nodiscard]] constexpr bool IsBarrierRangeValidConstexpr(const Barrier& barrier) noexcept {
    if (barrier.handle == 0u) {
        return false;
    }
    if (barrier.kind == ResourceKind::Buffer) {
        return HasValidBufferBarrierRange(barrier.bufferOffset, barrier.bufferSize);
    }
    if (barrier.kind == ResourceKind::Texture) {
        return HasValidTextureSubresourceRange(barrier.baseMipLevel, barrier.mipLevelCount, barrier.baseArrayLayer,
                                               barrier.layerCount);
    }
    return false;
}

[[nodiscard]] constexpr bool BarrierMasksAndLayoutsMatch(const Barrier& a, const Barrier& b) noexcept {
    return a.srcStageMask == b.srcStageMask && a.dstStageMask == b.dstStageMask &&
           a.srcAccessMask == b.srcAccessMask && a.dstAccessMask == b.dstAccessMask && a.oldLayout == b.oldLayout &&
           a.newLayout == b.newLayout;
}

[[nodiscard]] constexpr bool BarrierBufferRangesOverlapOrAdjacent(u64 aOffset, u64 aSize, u64 bOffset,
                                                                  u64 bSize) noexcept {
    if (!HasValidBufferBarrierRange(aOffset, aSize) || !HasValidBufferBarrierRange(bOffset, bSize)) {
        return false;
    }
    const u64 aEnd = aOffset + aSize;
    const u64 bEnd = bOffset + bSize;
    return aOffset <= bEnd && bOffset <= aEnd;
}

[[nodiscard]] constexpr bool BarrierBufferRangesStrictlyOverlap(u64 aOffset, u64 aSize, u64 bOffset,
                                                                u64 bSize) noexcept {
    if (!HasValidBufferBarrierRange(aOffset, aSize) || !HasValidBufferBarrierRange(bOffset, bSize)) {
        return false;
    }
    const u64 aEnd = aOffset + aSize;
    const u64 bEnd = bOffset + bSize;
    return aOffset < bEnd && bOffset < aEnd;
}

[[nodiscard]] constexpr bool BarrierAspectsOverlap(TextureAspect a, TextureAspect b) noexcept {
    return a == b || a == TextureAspect::All || b == TextureAspect::All;
}

[[nodiscard]] constexpr bool BarrierSubresourcesOverlap(const Barrier& a, const Barrier& b) noexcept {
    if (a.kind != ResourceKind::Texture || b.kind != ResourceKind::Texture || !IsBarrierRangeValidConstexpr(a) ||
        !IsBarrierRangeValidConstexpr(b)) {
        return false;
    }
    const u64 aMipStart = a.baseMipLevel;
    const u64 aMipEnd = aMipStart + a.mipLevelCount;
    const u64 bMipStart = b.baseMipLevel;
    const u64 bMipEnd = bMipStart + b.mipLevelCount;
    if (aMipStart >= bMipEnd || bMipStart >= aMipEnd) {
        return false;
    }
    const u64 aLayerStart = a.baseArrayLayer;
    const u64 aLayerEnd = aLayerStart + a.layerCount;
    const u64 bLayerStart = b.baseArrayLayer;
    const u64 bLayerEnd = bLayerStart + b.layerCount;
    if (aLayerStart >= bLayerEnd || bLayerStart >= aLayerEnd) {
        return false;
    }
    return BarrierAspectsOverlap(a.aspect, b.aspect);
}

[[nodiscard]] constexpr bool BarrierSubresourcesMergeable(const Barrier& a, const Barrier& b) noexcept {
    if (a.kind != ResourceKind::Texture || b.kind != ResourceKind::Texture || !IsBarrierRangeValidConstexpr(a) ||
        !IsBarrierRangeValidConstexpr(b)) {
        return false;
    }
    const u64 aMipStart = a.baseMipLevel;
    const u64 aMipEnd = aMipStart + a.mipLevelCount;
    const u64 bMipStart = b.baseMipLevel;
    const u64 bMipEnd = bMipStart + b.mipLevelCount;
    const u64 aLayerStart = a.baseArrayLayer;
    const u64 aLayerEnd = aLayerStart + a.layerCount;
    const u64 bLayerStart = b.baseArrayLayer;
    const u64 bLayerEnd = bLayerStart + b.layerCount;
    if ((aMipStart <= bMipStart && bMipEnd <= aMipEnd && aLayerStart <= bLayerStart && bLayerEnd <= aLayerEnd) ||
        (bMipStart <= aMipStart && aMipEnd <= bMipEnd && bLayerStart <= aLayerStart && aLayerEnd <= bLayerEnd)) {
        return true;
    }
    if (aMipStart == bMipStart && aMipEnd == bMipEnd && aLayerStart <= bLayerEnd && bLayerStart <= aLayerEnd) {
        return true;
    }
    if (aLayerStart == bLayerStart && aLayerEnd == bLayerEnd && aMipStart <= bMipEnd && bMipStart <= aMipEnd) {
        return true;
    }
    return false;
}

[[nodiscard]] constexpr bool CanMergeBarriersConstexpr(const Barrier& a, const Barrier& b) noexcept {
    if (!IsBarrierRangeValidConstexpr(a) || !IsBarrierRangeValidConstexpr(b) || a.kind != b.kind ||
        a.handle != b.handle || !BarrierMasksAndLayoutsMatch(a, b)) {
        return false;
    }
    if (a.kind == ResourceKind::Buffer) {
        return BarrierBufferRangesOverlapOrAdjacent(a.bufferOffset, a.bufferSize, b.bufferOffset, b.bufferSize);
    }
    return a.aspect == b.aspect && BarrierSubresourcesMergeable(a, b);
}

[[nodiscard]] constexpr bool BarriersConflictConstexpr(const Barrier& a, const Barrier& b) noexcept {
    if (!IsBarrierRangeValidConstexpr(a) || !IsBarrierRangeValidConstexpr(b) || a.kind != b.kind ||
        a.handle != b.handle) {
        return false;
    }
    if (a.kind == ResourceKind::Buffer) {
        return BarrierBufferRangesStrictlyOverlap(a.bufferOffset, a.bufferSize, b.bufferOffset, b.bufferSize) &&
               !BarrierMasksAndLayoutsMatch(a, b);
    }
    return BarrierSubresourcesOverlap(a, b) && (!BarrierMasksAndLayoutsMatch(a, b) || a.aspect != b.aspect);
}

// ABI / stateless utility and constexpr barrier-algebra invariants.
static_assert(std::is_empty_v<BarrierCompiler>, "BarrierCompiler must remain a stateless utility class");
static_assert(BarrierBufferRangesOverlapOrAdjacent(0u, 64u, 64u, 64u));
static_assert(!BarrierBufferRangesStrictlyOverlap(0u, 64u, 64u, 64u));
static_assert(BarrierBufferRangesStrictlyOverlap(0u, 65u, 64u, 64u));
static_assert(!BarrierBufferRangesOverlapOrAdjacent(0u, 64u, 65u, 64u));
static_assert(!BarrierBufferRangesOverlapOrAdjacent(UINT64_MAX - 8u, 16u, 0u, 64u));
static_assert(BarrierAspectsOverlap(TextureAspect::All, TextureAspect::Depth) &&
              !BarrierAspectsOverlap(TextureAspect::Depth, TextureAspect::Stencil));
static_assert(CanMergeBarriersConstexpr(
        Barrier{ResourceKind::Buffer, 1u, 0u, 64u, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::Transfer,
                PipelineStage::VertexInput, AccessFlags::TransferWrite, AccessFlags::VertexBufferRead,
                ResourceLayout::Undefined, ResourceLayout::Undefined},
        Barrier{ResourceKind::Buffer, 1u, 64u, 64u, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::Transfer,
                PipelineStage::VertexInput, AccessFlags::TransferWrite, AccessFlags::VertexBufferRead,
                ResourceLayout::Undefined, ResourceLayout::Undefined}));
static_assert(!BarriersConflictConstexpr(
        Barrier{ResourceKind::Buffer, 1u, 0u, 64u, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::Transfer,
                PipelineStage::VertexInput, AccessFlags::TransferWrite, AccessFlags::VertexBufferRead,
                ResourceLayout::Undefined, ResourceLayout::Undefined},
        Barrier{ResourceKind::Buffer, 1u, 64u, 64u, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::VertexShader,
                PipelineStage::Transfer, AccessFlags::UniformRead, AccessFlags::TransferWrite,
                ResourceLayout::Undefined, ResourceLayout::Undefined}));
static_assert(BarriersConflictConstexpr(
        Barrier{ResourceKind::Buffer, 1u, 0u, 64u, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::Transfer,
                PipelineStage::VertexInput, AccessFlags::TransferWrite, AccessFlags::VertexBufferRead,
                ResourceLayout::Undefined, ResourceLayout::Undefined},
        Barrier{ResourceKind::Buffer, 1u, 32u, 64u, 0u, 1u, 0u, 1u, TextureAspect::Color, PipelineStage::VertexShader,
                PipelineStage::Transfer, AccessFlags::UniformRead, AccessFlags::TransferWrite,
                ResourceLayout::Undefined, ResourceLayout::Undefined}));
static_assert(!CanMergeBarriersConstexpr(
        Barrier{ResourceKind::Texture, 2u, 0u, 0u, 0u, 2u, 0u, 2u, TextureAspect::Color, PipelineStage::Transfer,
                PipelineStage::FragmentShader, AccessFlags::TransferWrite, AccessFlags::SampledTextureRead,
                ResourceLayout::CopyDst, ResourceLayout::ShaderReadOnly},
        Barrier{ResourceKind::Texture, 2u, 0u, 0u, 1u, 2u, 1u, 2u, TextureAspect::Color, PipelineStage::Transfer,
                PipelineStage::FragmentShader, AccessFlags::TransferWrite, AccessFlags::SampledTextureRead,
                ResourceLayout::CopyDst, ResourceLayout::ShaderReadOnly}));

} // namespace nova::rhi
