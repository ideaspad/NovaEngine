#include "sync/barrier_compiler.hpp"

namespace nova::rhi {

namespace {

[[nodiscard]] bool RangesOverlapOrAdjacent(u64 aOffset, u64 aSize, u64 bOffset, u64 bSize) noexcept {
    const u64 aEnd = aOffset + aSize;
    const u64 bEnd = bOffset + bSize;
    return aOffset <= bEnd && bOffset <= aEnd;
}

[[nodiscard]] bool SubresourcesMergeable(const Barrier& a, const Barrier& b) noexcept {
    // Same mip range, adjacent/overlapping layer range.
    if (a.baseMipLevel == b.baseMipLevel && a.mipLevelCount == b.mipLevelCount &&
        (a.baseArrayLayer <= b.baseArrayLayer + b.layerCount) &&
        (b.baseArrayLayer <= a.baseArrayLayer + a.layerCount)) {
        return true;
    }
    // Same layer range, adjacent/overlapping mip range.
    if (a.baseArrayLayer == b.baseArrayLayer && a.layerCount == b.layerCount &&
        (a.baseMipLevel <= b.baseMipLevel + b.mipLevelCount) &&
        (b.baseMipLevel <= a.baseMipLevel + a.mipLevelCount)) {
        return true;
    }
    // Two-dimensional rectangle overlap/adjacency: identical one axis and
    // adjacent on the other is required; general diagonal overlap is rejected.
    return false;
}

} // namespace

bool BarrierCompiler::CanMerge(const Barrier& a, const Barrier& b) noexcept {
    if (a.kind != b.kind || a.handle != b.handle || a.aspect != b.aspect) {
        return false;
    }
    if (a.kind != ResourceKind::Buffer && a.kind != ResourceKind::Texture) {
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
    if (a.kind != b.kind || a.handle != b.handle) {
        return false;
    }
    if (a.kind == ResourceKind::Buffer) {
        if (!RangesOverlapOrAdjacent(a.bufferOffset, a.bufferSize, b.bufferOffset, b.bufferSize)) {
            return false;
        }
    } else if (!SubresourcesMergeable(a, b)) {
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
Result<void> MergeBarriersImpl(Span<const Barrier> input, Vec& out) noexcept {
    if (!out.Reserve(out.Size() + input.Size())) {
        return Result<void>::Failure(
                NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BarrierCompiler", "output allocation failed", 1));
    }
    for (size_t i = 0; i < input.Size(); ++i) {
        const Barrier& incoming = input[i];
        bool merged = false;
        for (size_t j = 0; j < out.Size(); ++j) {
            Barrier* existing = out.TryGet(j);
            if (BarrierCompiler::TryMergeInto(*existing, incoming)) {
                size_t k = j + 1;
                while (k < out.Size()) {
                    if (BarrierCompiler::TryMergeInto(*out.TryGet(j), *out.TryGet(k))) {
                        for (size_t m = k; m + 1 < out.Size(); ++m) {
                            *out.TryGet(m) = *out.TryGet(m + 1);
                        }
                        out.PopBack();
                    } else {
                        ++k;
                    }
                }
                merged = true;
                break;
            }
        }
        if (!merged && !out.TryPushBack(incoming)) {
            return Result<void>::Failure(
                    NOVA_RHI_MAKE_ERROR(ErrorCode::OutOfMemory, "RHI.BarrierCompiler", "output push failed", 2));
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
