#include "sync/barrier_compiler.hpp"

#include "memory/capacity.hpp"

namespace nova::rhi {

namespace {

[[nodiscard]] bool HasValidBarrierRange(const Barrier& barrier) noexcept {
    if (barrier.handle == 0u) {
        return false;
    }
    if (barrier.kind == ResourceKind::Buffer) {
        return barrier.bufferSize != 0u && barrier.bufferOffset <= UINT64_MAX - barrier.bufferSize;
    }
    if (barrier.kind == ResourceKind::Texture) {
        return barrier.mipLevelCount != 0u && barrier.layerCount != 0u &&
               barrier.baseMipLevel <= UINT32_MAX - barrier.mipLevelCount &&
               barrier.baseArrayLayer <= UINT32_MAX - barrier.layerCount;
    }
    return false;
}

[[nodiscard]] bool RangesOverlapOrAdjacent(u64 aOffset, u64 aSize, u64 bOffset, u64 bSize) noexcept {
    if (aSize == 0u || bSize == 0u || aOffset > UINT64_MAX - aSize || bOffset > UINT64_MAX - bSize) {
        return false;
    }
    const u64 aEnd = aOffset + aSize;
    const u64 bEnd = bOffset + bSize;
    return aOffset <= bEnd && bOffset <= aEnd;
}

[[nodiscard]] bool RangesStrictlyOverlap(u64 aOffset, u64 aSize, u64 bOffset, u64 bSize) noexcept {
    if (aSize == 0u || bSize == 0u || aOffset > UINT64_MAX - aSize || bOffset > UINT64_MAX - bSize) {
        return false;
    }
    const u64 aEnd = aOffset + aSize;
    const u64 bEnd = bOffset + bSize;
    return aOffset < bEnd && bOffset < aEnd;
}

[[nodiscard]] bool AspectsOverlap(TextureAspect a, TextureAspect b) noexcept {
    return a == b || a == TextureAspect::All || b == TextureAspect::All;
}

[[nodiscard]] bool SubresourcesOverlap(const Barrier& a, const Barrier& b) noexcept {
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
    return AspectsOverlap(a.aspect, b.aspect);
}

[[nodiscard]] bool SubresourcesMergeable(const Barrier& a, const Barrier& b) noexcept {
    const u64 aMipStart = a.baseMipLevel;
    const u64 aMipEnd = aMipStart + a.mipLevelCount;
    const u64 bMipStart = b.baseMipLevel;
    const u64 bMipEnd = bMipStart + b.mipLevelCount;
    const u64 aLayerStart = a.baseArrayLayer;
    const u64 aLayerEnd = aLayerStart + a.layerCount;
    const u64 bLayerStart = b.baseArrayLayer;
    const u64 bLayerEnd = bLayerStart + b.layerCount;

    // One subresource rectangle completely contains the other (elides redundant sub-barrier).
    if ((aMipStart <= bMipStart && bMipEnd <= aMipEnd && aLayerStart <= bLayerStart && bLayerEnd <= aLayerEnd) ||
        (bMipStart <= aMipStart && aMipEnd <= bMipEnd && bLayerStart <= aLayerStart && aLayerEnd <= bLayerEnd)) {
        return true;
    }
    // Same mip range, adjacent/overlapping layer range.
    if (aMipStart == bMipStart && aMipEnd == bMipEnd && aLayerStart <= bLayerEnd && bLayerStart <= aLayerEnd) {
        return true;
    }
    // Same layer range, adjacent/overlapping mip range.
    if (aLayerStart == bLayerStart && aLayerEnd == bLayerEnd && aMipStart <= bMipEnd && bMipStart <= aMipEnd) {
        return true;
    }
    // Two-dimensional rectangle overlap/adjacency: identical one axis and
    // adjacent on the other (or full containment) is required; general diagonal overlap is rejected.
    return false;
}

} // namespace

bool BarrierCompiler::CanMerge(const Barrier& a, const Barrier& b) noexcept {
    if (!HasValidBarrierRange(a) || !HasValidBarrierRange(b)) {
        return false;
    }
    if (a.kind != b.kind || a.handle != b.handle) {
        return false;
    }
    if (a.kind == ResourceKind::Texture && a.aspect != b.aspect) {
        return false;
    }
    if (a.srcStageMask != b.srcStageMask || b.dstStageMask != a.dstStageMask ||
        a.srcAccessMask != b.srcAccessMask || a.dstAccessMask != b.dstAccessMask ||
        a.oldLayout != b.oldLayout || a.newLayout != b.newLayout) {
        return false;
    }
    if (a.kind == ResourceKind::Buffer) {
        return RangesOverlapOrAdjacent(a.bufferOffset, a.bufferSize, b.bufferOffset, b.bufferSize);
    }
    return SubresourcesMergeable(a, b);
}

bool BarrierCompiler::Conflicts(const Barrier& a, const Barrier& b) noexcept {
    if (!HasValidBarrierRange(a) || !HasValidBarrierRange(b)) {
        return false;
    }
    if (a.kind != b.kind || a.handle != b.handle) {
        return false;
    }
    if (a.kind == ResourceKind::Buffer) {
        if (!RangesStrictlyOverlap(a.bufferOffset, a.bufferSize, b.bufferOffset, b.bufferSize)) {
            return false;
        }
        return a.srcStageMask != b.srcStageMask || a.dstStageMask != b.dstStageMask ||
               a.srcAccessMask != b.srcAccessMask || a.dstAccessMask != b.dstAccessMask ||
               a.oldLayout != b.oldLayout || a.newLayout != b.newLayout;
    }
    if (!SubresourcesOverlap(a, b)) {
        return false;
    }
    return a.srcStageMask != b.srcStageMask || a.dstStageMask != b.dstStageMask ||
           a.srcAccessMask != b.srcAccessMask || a.dstAccessMask != b.dstAccessMask ||
           a.oldLayout != b.oldLayout || a.newLayout != b.newLayout || a.aspect != b.aspect;
}

bool BarrierCompiler::TryMergeInto(Barrier& target, const Barrier& incoming) noexcept {
    if (!CanMerge(target, incoming)) {
        return false;
    }
    if (target.kind == ResourceKind::Buffer) {
        const u64 targetEnd = target.bufferOffset + target.bufferSize;
        const u64 incomingEnd = incoming.bufferOffset + incoming.bufferSize;
        const u64 newStart = target.bufferOffset < incoming.bufferOffset ? target.bufferOffset : incoming.bufferOffset;
        const u64 newEnd = targetEnd > incomingEnd ? targetEnd : incomingEnd;
        target.bufferOffset = newStart;
        target.bufferSize = newEnd - newStart;
        return true;
    }
    const u32 targetMipEnd = target.baseMipLevel + target.mipLevelCount;
    const u32 incomingMipEnd = incoming.baseMipLevel + incoming.mipLevelCount;
    const u32 targetLayerEnd = target.baseArrayLayer + target.layerCount;
    const u32 incomingLayerEnd = incoming.baseArrayLayer + incoming.layerCount;
    const u32 newMipStart = target.baseMipLevel < incoming.baseMipLevel ? target.baseMipLevel : incoming.baseMipLevel;
    const u32 newMipEnd = targetMipEnd > incomingMipEnd ? targetMipEnd : incomingMipEnd;
    const u32 newLayerStart =
            target.baseArrayLayer < incoming.baseArrayLayer ? target.baseArrayLayer : incoming.baseArrayLayer;
    const u32 newLayerEnd = targetLayerEnd > incomingLayerEnd ? targetLayerEnd : incomingLayerEnd;
    target.baseMipLevel = newMipStart;
    target.mipLevelCount = newMipEnd - newMipStart;
    target.baseArrayLayer = newLayerStart;
    target.layerCount = newLayerEnd - newLayerStart;
    return true;
}

namespace {

template <typename Vec>
void EraseBarrierAt(Vec& out, size_t index) noexcept {
    for (size_t m = index; m + 1u < out.Size(); ++m) {
        *out.TryGet(m) = *out.TryGet(m + 1u);
    }
    out.PopBack();
}

template <typename Vec>
[[nodiscard]] bool CanCommutePastRange(const Vec& out, size_t begin, size_t end, const Barrier& barrier) noexcept {
    for (size_t m = begin; m < end; ++m) {
        if (BarrierCompiler::Conflicts(*out.TryGet(m), barrier)) {
            return false;
        }
    }
    return true;
}

template <typename Vec>
Result<void> MergeBarriersImpl(Span<const Barrier> input, Vec& out) noexcept {
    if (input.IsEmpty()) {
        return Result<void>::Success();
    }
    for (size_t i = 0; i < input.Size(); ++i) {
        if (!HasValidBarrierRange(input[i])) {
            return Result<void>::Failure(NOVA_RHI_MAKE_ERROR(
                    ErrorCode::InvalidArgument, "RHI.BarrierCompiler", "invalid barrier handle or range",
                    static_cast<u32>(i + 1u)));
        }
    }
    size_t requiredCapacity = 0;
    if (!CheckAddSize(out.Size(), input.Size(), requiredCapacity) || !out.Reserve(requiredCapacity)) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BarrierCompiler", "output allocation failed", 1));
    }
    for (size_t i = 0; i < input.Size(); ++i) {
        const Barrier& incoming = input[i];
        size_t mergedIdx = static_cast<size_t>(-1);
        for (size_t rev = out.Size(); rev > 0u; --rev) {
            const size_t idx = rev - 1u;
            Barrier* existing = out.TryGet(idx);
            if (BarrierCompiler::TryMergeInto(*existing, incoming)) {
                mergedIdx = idx;
                break;
            }
            if (BarrierCompiler::Conflicts(*existing, incoming)) {
                break;
            }
        }
        if (mergedIdx == static_cast<size_t>(-1)) {
            if (!out.TryPushBack(incoming)) {
                return Result<void>::Failure(
                        NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BarrierCompiler", "output push failed", 2));
            }
            mergedIdx = out.Size() - 1u;
        }
        // Transitive coalescing without crossing any conflicting intervening barrier.
        bool progress = true;
        while (progress) {
            progress = false;
            size_t k = mergedIdx + 1u;
            while (k < out.Size()) {
                const Barrier candidate = *out.TryGet(k);
                if (BarrierCompiler::CanMerge(*out.TryGet(mergedIdx), candidate) &&
                    CanCommutePastRange(out, mergedIdx + 1u, k, candidate) &&
                    BarrierCompiler::TryMergeInto(*out.TryGet(mergedIdx), candidate)) {
                    EraseBarrierAt(out, k);
                    progress = true;
                } else {
                    ++k;
                }
            }
            for (size_t rev = mergedIdx; rev > 0u; --rev) {
                const size_t p = rev - 1u;
                const Barrier current = *out.TryGet(mergedIdx);
                if (BarrierCompiler::TryMergeInto(*out.TryGet(p), current)) {
                    EraseBarrierAt(out, mergedIdx);
                    mergedIdx = p;
                    progress = true;
                    break;
                }
                if (BarrierCompiler::Conflicts(*out.TryGet(p), current)) {
                    break;
                }
            }
        }
    }
    return Result<void>::Success();
}

} // namespace

Result<void> BarrierCompiler::Merge(Span<const Barrier> input, Array<Barrier>& out) noexcept {
    return MergeBarriersImpl(input, out);
}

Result<void> BarrierCompiler::Merge(Span<const Barrier> input, detail::PodVec<Barrier>& out) noexcept {
    return MergeBarriersImpl(input, out);
}

} // namespace nova::rhi
