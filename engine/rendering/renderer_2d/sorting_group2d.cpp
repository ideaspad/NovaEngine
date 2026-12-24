#include "sorting_group2d.hpp"

#include <cmath>
#include <cstring>

#include "hash/hash.hpp"

namespace nova::render {

namespace {

[[nodiscard]] Error MakeSortError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("Renderer2D.SortingGroup2D"), StringView(message), position};
}

[[nodiscard]] float NormalizeZero(float v) noexcept { return (v == 0.0f) ? 0.0f : v; }

[[nodiscard]] size_t NextGrowthSort(size_t current, size_t needed) noexcept {
    size_t next = current > 0u ? current : 64u;
    while (next < needed) {
        if (next > (static_cast<size_t>(-1) / 2u)) {
            return needed;
        }
        next *= 2u;
    }
    return next;
}

template <typename T>
[[nodiscard]] bool EnsureCap(Array<T>& arr, size_t needed) noexcept {
    if (needed <= arr.Capacity()) {
        return true;
    }
    return arr.Reserve(NextGrowthSort(arr.Capacity(), needed));
}

[[nodiscard]] bool FindGroupSlotById(Span<const SortingGroupNode2D> groups, uint32_t groupId,
                                     uint32_t& outSlot) noexcept {
    if (groupId == 0u) {
        outSlot = 0u;
        return true;
    }
    for (size_t i = 0u; i < groups.Size(); ++i) {
        if (groups[i].groupId == groupId) {
            outSlot = static_cast<uint32_t>(i + 1u);
            return true;
        }
    }
    return false;
}

[[nodiscard]] Result<float> ComputeSortProjectionForMode(SortingMode2D mode, SortAxis2D unitAxis, Vec2 anchorPos,
                                                         float zDepth, bool isOpaque, bool hasDepthAttachment,
                                                         uint32_t errPos) noexcept {
    switch (mode) {
        case SortingMode2D::NormalPainterOrder:
        case SortingMode2D::ScreenCanvasPaintOrder:
            return 0.0f;
        case SortingMode2D::LocalAxisProjection:
            return ComputeAxialProjection2D(anchorPos, unitAxis);
        case SortingMode2D::TransparentDepthBackToFront:
            if (!IsFiniteFloat2D(zDepth) || zDepth < 0.0f || zDepth > 1.0f) {
                return MakeSortError(ErrorCode::InvalidArgument,
                                     "TransparentDepthBackToFront requires finite zDepth in [0, 1]", errPos);
            }
            return NormalizeZero(-zDepth);
        case SortingMode2D::ExplicitDepthOpaqueFrontToBack:
            if (!hasDepthAttachment || !isOpaque || !IsFiniteFloat2D(zDepth) || zDepth < 0.0f || zDepth > 1.0f) {
                return MakeSortError(ErrorCode::InvalidArgument,
                                     "ExplicitDepthOpaqueFrontToBack requires depth attachment, opaque item, and "
                                     "finite zDepth in [0, 1]",
                                     errPos);
            }
            return NormalizeZero(zDepth);
        case SortingMode2D::QuantizedYSort:
            return 0.0f;
    }
    return MakeSortError(ErrorCode::InvalidArgument, "invalid SortingMode2D", errPos);
}

} // namespace

Result<void> ValidateYSortRange2D(const YSortRange2D& range) noexcept {
    if (!IsFiniteFloat2D(range.minY) || !IsFiniteFloat2D(range.maxY)) {
        return MakeSortError(ErrorCode::InvalidArgument, "Y-sort range bounds must be finite", 1u);
    }
    if (!(range.minY < range.maxY)) {
        return MakeSortError(ErrorCode::InvalidArgument, "Y-sort range requires minY < maxY", 2u);
    }
    if (range.quantizationBits == 0u || range.quantizationBits > kMaxSortQuantizationBits) {
        return MakeSortError(ErrorCode::InvalidArgument, "Y-sort quantizationBits must be in [1, 32]", 3u);
    }
    const double span = static_cast<double>(range.maxY) - static_cast<double>(range.minY);
    if (!std::isfinite(span) || !(span > 0.0)) {
        return MakeSortError(ErrorCode::InvalidArgument, "Y-sort range span must be finite and positive", 4u);
    }
    return Result<void>::Success();
}

Result<uint32_t> ComputeQuantizedSortKey(float value, float minValue, float maxValue, uint32_t quantizationBits,
                                         bool invert) noexcept {
    if (!IsFiniteFloat2D(value)) {
        return MakeSortError(ErrorCode::InvalidArgument, "quantized sort value must be finite", 1u);
    }
    const YSortRange2D range{minValue, maxValue, quantizationBits, invert};
    const Result<void> valid = ValidateYSortRange2D(range);
    if (valid.IsErr()) {
        return valid.GetError();
    }
    const uint32_t maxKey =
        (quantizationBits == kMaxSortQuantizationBits) ? UINT32_MAX : ((uint32_t{1u} << quantizationBits) - 1u);

    const double dMin = static_cast<double>(minValue);
    const double dMax = static_cast<double>(maxValue);
    const double span = dMax - dMin;
    const double dVal = static_cast<double>(value);
    if (dVal <= dMin) {
        return invert ? maxKey : 0u;
    }
    if (dVal >= dMax) {
        return invert ? 0u : maxKey;
    }
    double normalized = (dVal - dMin) / span;
    if (normalized <= 0.0) {
        normalized = 0.0;
    } else if (normalized >= 1.0) {
        normalized = 1.0;
    }
    const double scaled = normalized * static_cast<double>(maxKey);
    const double rounded = std::floor(scaled + 0.5);
    uint32_t quantized = 0u;
    if (rounded <= 0.0) {
        quantized = 0u;
    } else if (rounded >= static_cast<double>(maxKey)) {
        quantized = maxKey;
    } else {
        quantized = static_cast<uint32_t>(rounded);
    }
    return invert ? (maxKey - quantized) : quantized;
}

Result<uint32_t> ComputeYSortKey(float worldY, float minY, float maxY, bool invertY) noexcept {
    return ComputeQuantizedSortKey(worldY, minY, maxY, kDefaultYSortQuantizationBits, invertY);
}

Result<ComposedSortKey2D> ComposeYSortKey(int16_t sortingLayer, int16_t orderInLayer, float worldY, float minY,
                                          float maxY, bool invertY, SourceOrderKey2D tieBreaker,
                                          uint32_t quantizationBits) noexcept {
    const Result<uint32_t> yKey = ComputeQuantizedSortKey(worldY, minY, maxY, quantizationBits, invertY);
    if (yKey.IsErr()) {
        return yKey.GetError();
    }
    return ComposeSortingGroupKey(sortingLayer, orderInLayer, yKey.Value(), tieBreaker);
}

Result<ComposedSortKey2D> ComposeSortingGroupYSortKey(const SortingGroupNode2D& group, float minY, float maxY,
                                                      bool invertY, uint32_t quantizationBits) noexcept {
    return ComposeYSortKey(group.sortingLayer, group.orderInLayer, group.anchorPos.y, minY, maxY, invertY,
                           group.sourceOrder, quantizationBits);
}

Result<ComposedSortKey2D> ComposeSortingLeafYSortKey(const SortingLeafItem2D& leaf, float minY, float maxY,
                                                     bool invertY, uint32_t quantizationBits) noexcept {
    return ComposeYSortKey(leaf.sortingLayer, leaf.orderInLayer, leaf.anchorPos.y, minY, maxY, invertY,
                           leaf.sourceOrder, quantizationBits);
}

Result<SortAxis2D> NormalizeSortAxis2D(float x, float y) noexcept {
    if (!IsFiniteFloat2D(x) || !IsFiniteFloat2D(y)) {
        return MakeSortError(ErrorCode::InvalidArgument, "sort axis components must be finite", 1u);
    }
    const double dx = static_cast<double>(x);
    const double dy = static_cast<double>(y);
    const double lenSq = dx * dx + dy * dy;
    if (!(lenSq > 0.0) || !std::isfinite(lenSq)) {
        return MakeSortError(ErrorCode::InvalidArgument, "sort axis must have non-zero length", 2u);
    }
    const double invLen = 1.0 / std::sqrt(lenSq);
    const float nx = NormalizeZero(static_cast<float>(dx * invLen));
    const float ny = NormalizeZero(static_cast<float>(dy * invLen));
    if (!IsFiniteFloat2D(nx) || !IsFiniteFloat2D(ny)) {
        return MakeSortError(ErrorCode::InvalidArgument, "normalized sort axis is non-finite", 3u);
    }
    return SortAxis2D{nx, ny};
}

Result<float> ComputeAxialProjection2D(Vec2 anchor, SortAxis2D unitAxis) noexcept {
    if (!IsFiniteFloat2D(anchor.x) || !IsFiniteFloat2D(anchor.y) || !IsFiniteFloat2D(unitAxis.x) ||
        !IsFiniteFloat2D(unitAxis.y)) {
        return MakeSortError(ErrorCode::InvalidArgument, "axial projection inputs must be finite", 1u);
    }
    const float dot = anchor.x * unitAxis.x + anchor.y * unitAxis.y;
    if (!IsFiniteFloat2D(dot)) {
        return MakeSortError(ErrorCode::InvalidArgument, "axial projection overflowed to non-finite", 2u);
    }
    return NormalizeZero(dot);
}

Result<void> ValidateOrderedDrawPlan2D(const OrderedDrawPlanView2D& plan, size_t sourceItemCount) noexcept {
    const size_t entryCount = plan.entries.Size();
    const size_t segCount = plan.segments.Size();
    if (entryCount == 0u) {
        if (segCount != 0u) {
            return MakeSortError(ErrorCode::InvalidArgument, "empty ordered plan must have zero segments", 1u);
        }
        return Result<void>::Success();
    }
    uint32_t prevSeq = 0u;
    for (size_t i = 0u; i < entryCount; ++i) {
        const OrderedDrawEntry2D& e = plan.entries[i];
        if (e.orderedSeq == 0u || e.orderedSeq <= prevSeq) {
            return MakeSortError(ErrorCode::InvalidArgument, "orderedSeq must be strictly increasing and non-zero",
                                 static_cast<uint32_t>(i));
        }
        if (e.itemIndex >= sourceItemCount) {
            return MakeSortError(ErrorCode::InvalidArgument, "ordered entry itemIndex out of bounds",
                                 static_cast<uint32_t>(i));
        }
        prevSeq = e.orderedSeq;
    }
    uint32_t covered = 0u;
    for (size_t s = 0u; s < segCount; ++s) {
        const OrderedSegment2D& seg = plan.segments[s];
        if (seg.entryCount == 0u) {
            return MakeSortError(ErrorCode::InvalidArgument, "empty segment in ordered plan",
                                 static_cast<uint32_t>(s));
        }
        if (seg.firstEntry != covered || seg.entryCount > entryCount - covered) {
            return MakeSortError(ErrorCode::InvalidArgument, "segments must contiguously cover entries without overlap",
                                 static_cast<uint32_t>(s));
        }
        const uint32_t firstActualSeq = plan.entries[seg.firstEntry].orderedSeq;
        const uint32_t lastActualSeq = plan.entries[seg.firstEntry + seg.entryCount - 1u].orderedSeq;
        if (seg.firstSeq != firstActualSeq || seg.lastSeq != lastActualSeq || seg.firstSeq > seg.lastSeq) {
            return MakeSortError(ErrorCode::InvalidArgument, "segment sequence range mismatch",
                                 static_cast<uint32_t>(s));
        }
        covered += seg.entryCount;
    }
    if (covered != entryCount) {
        return MakeSortError(ErrorCode::InvalidArgument, "segments do not cover all ordered entries",
                             static_cast<uint32_t>(segCount));
    }
    return Result<void>::Success();
}

Result<void> SortingDomain2D::Initialize(AllocatorContext allocator, size_t initialGroupCapacity,
                                         size_t initialItemCapacity) noexcept {
    if (!allocator.IsValid()) {
        return MakeSortError(ErrorCode::InvalidArgument, "valid allocator required for SortingDomain2D", 1u);
    }
    m_allocator = allocator;
    m_groups = Array<ResolvedGroup>(allocator);
    m_visitState = Array<uint8_t>(allocator);
    m_childCounts = Array<uint32_t>(allocator);
    m_childWriteOffsets = Array<uint32_t>(allocator);
    m_children = Array<ChildRef>(allocator);
    m_mergeScratch = Array<ChildRef>(allocator);
    m_dfsStack = Array<StackFrame>(allocator);
    m_leafKeysScratch = Array<SourceOrderKey2D>(allocator);
    m_leafKeysMergeScratch = Array<SourceOrderKey2D>(allocator);
    m_orderedEntries = Array<OrderedDrawEntry2D>(allocator);
    m_segments = Array<OrderedSegment2D>(allocator);

    const size_t grpCap = initialGroupCapacity + 1u;
    if (!m_groups.Reserve(grpCap) || !m_visitState.Reserve(grpCap) || !m_childCounts.Reserve(grpCap) ||
        !m_childWriteOffsets.Reserve(grpCap) || !m_dfsStack.Reserve(64u) ||
        (initialItemCapacity > 0u &&
         (!m_children.Reserve(initialItemCapacity + initialGroupCapacity) ||
          !m_mergeScratch.Reserve(initialItemCapacity + initialGroupCapacity) ||
          !m_leafKeysScratch.Reserve(initialItemCapacity) ||
          !m_leafKeysMergeScratch.Reserve(initialItemCapacity) || !m_orderedEntries.Reserve(initialItemCapacity))) ||
        !m_segments.Reserve(128u)) {
        return MakeSortError(ErrorCode::OutOfMemory, "SortingDomain2D initial reserve failed", 2u);
    }
    m_initialized = true;
    Reset();
    return Result<void>::Success();
}

void SortingDomain2D::Reset() noexcept {
    m_groups.Clear();
    m_visitState.Clear();
    m_childCounts.Clear();
    m_childWriteOffsets.Clear();
    m_children.Clear();
    m_mergeScratch.Clear();
    m_dfsStack.Clear();
    m_leafKeysScratch.Clear();
    m_leafKeysMergeScratch.Clear();
    m_orderedEntries.Clear();
    m_segments.Clear();
    m_orderHash = 0u;
    m_maxObservedDepth = 0u;
}

bool SortingDomain2D::ChildBefore(const ChildRef& a, const ChildRef& b, SortingMode2D mode) noexcept {
    if (mode == SortingMode2D::ScreenCanvasPaintOrder) {
        return a.sourceOrder < b.sourceOrder;
    }
    if (mode == SortingMode2D::QuantizedYSort) {
        const ComposedSortKey2D keyA =
            ComposeSortingGroupKey(a.sortingLayer, a.orderInLayer, a.quantizedKey, a.sourceOrder);
        const ComposedSortKey2D keyB =
            ComposeSortingGroupKey(b.sortingLayer, b.orderInLayer, b.quantizedKey, b.sourceOrder);
        return keyA < keyB;
    }
    if (a.sortingLayer != b.sortingLayer) {
        return a.sortingLayer < b.sortingLayer;
    }
    if (a.orderInLayer != b.orderInLayer) {
        return a.orderInLayer < b.orderInLayer;
    }
    if (a.projection != b.projection) {
        return a.projection < b.projection;
    }
    return a.sourceOrder < b.sourceOrder;
}

Result<void> SortingDomain2D::BuildPlan(const SortingDomainDesc2D& domain, Span<const SortingGroupNode2D> groups,
                                        Span<const SortingLeafItem2D> leaves) noexcept {
    if (!m_initialized) {
        return MakeSortError(ErrorCode::InvalidState, "SortingDomain2D not initialized", 1u);
    }
    Reset();
    m_domain = domain;

    SortAxis2D rootUnitAxis{0.0f, 1.0f};
    if (!domain.screenCanvasUI && domain.rootSortMode == SortingMode2D::LocalAxisProjection) {
        const Result<SortAxis2D> ax = NormalizeSortAxis2D(domain.rootAxis.x, domain.rootAxis.y);
        if (ax.IsErr()) {
            return ax.GetError();
        }
        rootUnitAxis = ax.Value();
    } else if (!domain.screenCanvasUI && domain.rootSortMode == SortingMode2D::QuantizedYSort) {
        const Result<void> validRange = ValidateYSortRange2D(domain.rootYSortRange);
        if (validRange.IsErr()) {
            return validRange.GetError();
        }
    }

    const size_t totalGroupSlots = groups.Size() + 1u;
    if (totalGroupSlots > UINT32_MAX - 1u || leaves.Size() > UINT32_MAX - totalGroupSlots) {
        return MakeSortError(ErrorCode::OutOfCapacity, "group or leaf count exceeds 32-bit index range", 2u);
    }
    if (!EnsureCap(m_groups, totalGroupSlots) || !EnsureCap(m_visitState, totalGroupSlots) ||
        !EnsureCap(m_childCounts, totalGroupSlots) || !EnsureCap(m_childWriteOffsets, totalGroupSlots)) {
        return MakeSortError(ErrorCode::OutOfMemory, "SortingDomain2D group table growth failed", 3u);
    }

    // Slot 0 = virtual root for this canvas/viewport domain.
    ResolvedGroup root{};
    root.groupId = 0u;
    root.effectiveParentIdx = 0u;
    root.childSortMode = domain.screenCanvasUI ? SortingMode2D::ScreenCanvasPaintOrder : domain.rootSortMode;
    root.unitChildAxis = rootUnitAxis;
    root.childYSortRange = domain.rootYSortRange;
    root.enabled = true;
    (void)m_groups.TryPushBack(root);
    (void)m_visitState.TryPushBack(0u);
    (void)m_childCounts.TryPushBack(0u);
    (void)m_childWriteOffsets.TryPushBack(0u);

    // Populate group slots 1..G and verify unique non-zero IDs and valid axes/ranges.
    for (size_t i = 0u; i < groups.Size(); ++i) {
        const SortingGroupNode2D& g = groups[i];
        if (g.groupId == 0u) {
            return MakeSortError(ErrorCode::InvalidArgument, "SortingGroupNode2D groupId 0 is reserved for virtual root",
                                 static_cast<uint32_t>(i));
        }
        for (size_t prev = 0u; prev < i; ++prev) {
            if (groups[prev].groupId == g.groupId) {
                return MakeSortError(ErrorCode::InvalidArgument, "duplicate SortingGroupNode2D groupId",
                                     static_cast<uint32_t>(i));
            }
        }
        SortAxis2D unitAxis{0.0f, 1.0f};
        if (!domain.screenCanvasUI && g.childSortMode == SortingMode2D::LocalAxisProjection) {
            const Result<SortAxis2D> ax = NormalizeSortAxis2D(g.childAxis.x, g.childAxis.y);
            if (ax.IsErr()) {
                return MakeSortError(ErrorCode::InvalidArgument, "invalid group child sort axis",
                                     static_cast<uint32_t>(i));
            }
            unitAxis = ax.Value();
        } else if (!domain.screenCanvasUI && g.childSortMode == SortingMode2D::QuantizedYSort) {
            const Result<void> validRange = ValidateYSortRange2D(g.childYSortRange);
            if (validRange.IsErr()) {
                return MakeSortError(ErrorCode::InvalidArgument, "invalid group child Y-sort range",
                                     static_cast<uint32_t>(i));
            }
        }
        ResolvedGroup rg{};
        rg.groupId = g.groupId;
        rg.sortingLayer = g.sortingLayer;
        rg.orderInLayer = g.orderInLayer;
        rg.childSortMode = domain.screenCanvasUI ? SortingMode2D::ScreenCanvasPaintOrder : g.childSortMode;
        rg.unitChildAxis = unitAxis;
        rg.childYSortRange = g.childYSortRange;
        rg.anchorPos = g.anchorPos;
        rg.zDepth = g.zDepth;
        rg.sourceOrder = g.sourceOrder;
        rg.effectiveClipChainId = g.explicitClipChainId;
        rg.enabled = g.enabled;
        rg.sortAtRoot = g.sortAtRoot;
        (void)m_groups.TryPushBack(rg);
        (void)m_visitState.TryPushBack(0u);
        (void)m_childCounts.TryPushBack(0u);
        (void)m_childWriteOffsets.TryPushBack(0u);
    }

    // Validate parent references and detect cycles in O(G) using 3-state walk (0=unvisited, 1=visiting, 2=done).
    const uint32_t maxDepthLimit = domain.maxGroupDepth > 0u ? domain.maxGroupDepth : 64u;
    for (size_t i = 0u; i < groups.Size(); ++i) {
        uint32_t curSlot = static_cast<uint32_t>(i + 1u);
        if (*m_visitState.TryGet(curSlot) == 2u) {
            continue;
        }
        uint32_t chainLen = 0u;
        uint32_t walk = curSlot;
        while (walk != 0u) {
            uint8_t& state = *m_visitState.TryGet(walk);
            if (state == 1u) {
                return MakeSortError(ErrorCode::InvalidArgument, "cycle detected in SortingGroup parent graph", walk);
            }
            if (state == 2u) {
                break;
            }
            state = 1u;
            ++chainLen;
            if (chainLen > maxDepthLimit + 1u) {
                return MakeSortError(ErrorCode::OutOfCapacity, "SortingGroup nesting depth exceeded maxGroupDepth",
                                     walk);
            }
            uint32_t parentSlot = 0u;
            if (!FindGroupSlotById(groups, groups[walk - 1u].parentGroupId, parentSlot)) {
                return MakeSortError(ErrorCode::InvalidArgument, "SortingGroup references missing parentGroupId", walk);
            }
            walk = parentSlot;
        }
        // Mark chain as done (2) and resolve nearest enabled sorting parent + inherited explicit clip chain.
        walk = curSlot;
        while (walk != 0u && *m_visitState.TryGet(walk) == 1u) {
            *m_visitState.TryGet(walk) = 2u;
            uint32_t parentSlot = 0u;
            (void)FindGroupSlotById(groups, groups[walk - 1u].parentGroupId, parentSlot);
            walk = parentSlot;
        }
    }

    // Resolve effective clip chain (along transform/hierarchy parent) and effective sorting parent for each group.
    for (size_t i = 0u; i < groups.Size(); ++i) {
        const uint32_t slot = static_cast<uint32_t>(i + 1u);
        ResolvedGroup& rg = *m_groups.TryGet(slot);

        // Inherit explicit clip chain from nearest ancestor with a non-zero clipChainId if none set locally.
        if (rg.effectiveClipChainId == 0u) {
            uint32_t anc = 0u;
            (void)FindGroupSlotById(groups, groups[i].parentGroupId, anc);
            while (anc != 0u) {
                if (groups[anc - 1u].explicitClipChainId != 0u) {
                    rg.effectiveClipChainId = groups[anc - 1u].explicitClipChainId;
                    break;
                }
                uint32_t nextAnc = 0u;
                (void)FindGroupSlotById(groups, groups[anc - 1u].parentGroupId, nextAnc);
                anc = nextAnc;
            }
        }

        if (!rg.enabled) {
            rg.effectiveParentIdx = 0u;
            continue;
        }
        if (rg.sortAtRoot) {
            // Promotes whole subtree to virtual root while preserving explicitClipChainId (order-mask.md §1).
            rg.effectiveParentIdx = 0u;
        } else {
            uint32_t anc = 0u;
            (void)FindGroupSlotById(groups, groups[i].parentGroupId, anc);
            while (anc != 0u && !m_groups.TryGet(anc)->enabled) {
                uint32_t nextAnc = 0u;
                (void)FindGroupSlotById(groups, groups[anc - 1u].parentGroupId, nextAnc);
                anc = nextAnc;
            }
            rg.effectiveParentIdx = anc;
        }
    }

    // Count visible leaves and validate duplicate full SourceOrderKey2D across visible leaves.
    size_t visibleLeafCount = 0u;
    for (size_t i = 0u; i < leaves.Size(); ++i) {
        if (leaves[i].visible) {
            ++visibleLeafCount;
        }
    }

    if (visibleLeafCount > 0u) {
        if (!EnsureCap(m_leafKeysScratch, visibleLeafCount) || !EnsureCap(m_leafKeysMergeScratch, visibleLeafCount)) {
            return MakeSortError(ErrorCode::OutOfMemory, "SortingDomain2D key validation buffer growth failed", 4u);
        }
        for (size_t i = 0u; i < leaves.Size(); ++i) {
            if (leaves[i].visible) {
                (void)m_leafKeysScratch.TryPushBack(leaves[i].sourceOrder);
                (void)m_leafKeysMergeScratch.TryPushBack(leaves[i].sourceOrder);
            }
        }
        // Bottom-up merge sort on leaf source keys to detect duplicates in O(N log N) with zero allocations.
        SourceOrderKey2D* kSrc = m_leafKeysScratch.Data();
        SourceOrderKey2D* kDst = m_leafKeysMergeScratch.Data();
        for (size_t width = 1u; width < visibleLeafCount; width = (width > visibleLeafCount / 2u) ? visibleLeafCount : width * 2u) {
            for (size_t left = 0u; left < visibleLeafCount;) {
                const size_t mid = (width < visibleLeafCount - left) ? (left + width) : visibleLeafCount;
                const size_t right = (width < visibleLeafCount - mid) ? (mid + width) : visibleLeafCount;
                size_t a = left;
                size_t b = mid;
                size_t out = left;
                while (a < mid && b < right) {
                    if (kSrc[b] < kSrc[a]) {
                        kDst[out++] = kSrc[b++];
                    } else {
                        kDst[out++] = kSrc[a++];
                    }
                }
                while (a < mid) kDst[out++] = kSrc[a++];
                while (b < right) kDst[out++] = kSrc[b++];
                left = right;
            }
            SourceOrderKey2D* tmp = kSrc;
            kSrc = kDst;
            kDst = tmp;
        }
        for (size_t i = 1u; i < visibleLeafCount; ++i) {
            if (kSrc[i - 1u] == kSrc[i]) {
                return MakeSortError(ErrorCode::InvalidArgument, "duplicate full SourceOrderKey2D in SortingDomain2D",
                                     static_cast<uint32_t>(i));
            }
        }
    }

    // Count children per parent group (enabled child groups + visible leaves).
    size_t totalChildren = 0u;
    for (size_t slot = 1u; slot < totalGroupSlots; ++slot) {
        const ResolvedGroup& rg = *m_groups.TryGet(slot);
        if (!rg.enabled) {
            continue;
        }
        *m_childCounts.TryGet(rg.effectiveParentIdx) += 1u;
        ++totalChildren;
    }

    for (size_t i = 0u; i < leaves.Size(); ++i) {
        const SortingLeafItem2D& lf = leaves[i];
        if (!lf.visible) {
            continue;
        }
        uint32_t parentSlot = 0u;
        if (!FindGroupSlotById(groups, lf.parentGroupId, parentSlot)) {
            return MakeSortError(ErrorCode::InvalidArgument, "SortingLeafItem2D references missing parentGroupId",
                                 static_cast<uint32_t>(i));
        }
        // Promote leaves out of disabled groups to nearest enabled ancestor.
        while (parentSlot != 0u && !m_groups.TryGet(parentSlot)->enabled) {
            uint32_t nextAnc = 0u;
            (void)FindGroupSlotById(groups, groups[parentSlot - 1u].parentGroupId, nextAnc);
            parentSlot = nextAnc;
        }
        *m_childCounts.TryGet(parentSlot) += 1u;
        ++totalChildren;
    }

    // Prefix sums with overflow protection.
    uint32_t runningOffset = 0u;
    for (size_t slot = 0u; slot < totalGroupSlots; ++slot) {
        const uint32_t c = *m_childCounts.TryGet(slot);
        if (c > UINT32_MAX - runningOffset) {
            return MakeSortError(ErrorCode::OutOfCapacity, "child prefix sum overflow", static_cast<uint32_t>(slot));
        }
        ResolvedGroup& rg = *m_groups.TryGet(slot);
        rg.firstChild = runningOffset;
        rg.childCount = c;
        *m_childWriteOffsets.TryGet(slot) = runningOffset;
        runningOffset += c;
    }

    if (!EnsureCap(m_children, totalChildren) || !EnsureCap(m_mergeScratch, totalChildren) ||
        !EnsureCap(m_orderedEntries, visibleLeafCount)) {
        return MakeSortError(ErrorCode::OutOfMemory, "SortingDomain2D children/output reserve failed", 5u);
    }
    for (size_t i = 0u; i < totalChildren; ++i) {
        (void)m_children.TryPushBack(ChildRef{});
        (void)m_mergeScratch.TryPushBack(ChildRef{});
    }

    // Populate child refs for enabled groups.
    for (size_t slot = 1u; slot < totalGroupSlots; ++slot) {
        const ResolvedGroup& rg = *m_groups.TryGet(slot);
        if (!rg.enabled) {
            continue;
        }
        const ResolvedGroup& parent = *m_groups.TryGet(rg.effectiveParentIdx);
        float projVal = 0.0f;
        uint32_t qKey = 0u;
        if (parent.childSortMode == SortingMode2D::QuantizedYSort) {
            const Result<uint32_t> qRes = ComputeQuantizedSortKey(
                rg.anchorPos.y, parent.childYSortRange.minY, parent.childYSortRange.maxY,
                parent.childYSortRange.quantizationBits, parent.childYSortRange.invertY);
            if (qRes.IsErr()) {
                return qRes.GetError();
            }
            qKey = qRes.Value();
        } else {
            const Result<float> proj = ComputeSortProjectionForMode(
                parent.childSortMode, parent.unitChildAxis, rg.anchorPos, rg.zDepth, true, domain.hasDepthAttachment,
                static_cast<uint32_t>(slot));
            if (proj.IsErr()) {
                return proj.GetError();
            }
            projVal = proj.Value();
        }
        uint32_t& dstPos = *m_childWriteOffsets.TryGet(rg.effectiveParentIdx);
        ChildRef ref{};
        ref.isGroup = true;
        ref.targetIdx = static_cast<uint32_t>(slot);
        ref.sortingLayer = rg.sortingLayer;
        ref.orderInLayer = rg.orderInLayer;
        ref.projection = projVal;
        ref.quantizedKey = qKey;
        ref.sourceOrder = rg.sourceOrder;
        ref.effectiveClipChainId = rg.effectiveClipChainId;
        *m_children.TryGet(dstPos++) = ref;
    }

    // Populate child refs for visible leaves.
    for (size_t i = 0u; i < leaves.Size(); ++i) {
        const SortingLeafItem2D& lf = leaves[i];
        if (!lf.visible) {
            continue;
        }
        uint32_t parentSlot = 0u;
        (void)FindGroupSlotById(groups, lf.parentGroupId, parentSlot);
        uint32_t effectiveClip = lf.explicitClipChainId;
        if (effectiveClip == 0u && parentSlot != 0u) {
            effectiveClip = m_groups.TryGet(parentSlot)->effectiveClipChainId;
        }
        while (parentSlot != 0u && !m_groups.TryGet(parentSlot)->enabled) {
            uint32_t nextAnc = 0u;
            (void)FindGroupSlotById(groups, groups[parentSlot - 1u].parentGroupId, nextAnc);
            parentSlot = nextAnc;
        }
        const ResolvedGroup& parent = *m_groups.TryGet(parentSlot);
        float projVal = 0.0f;
        uint32_t qKey = 0u;
        if (parent.childSortMode == SortingMode2D::QuantizedYSort) {
            const Result<uint32_t> qRes = ComputeQuantizedSortKey(
                lf.anchorPos.y, parent.childYSortRange.minY, parent.childYSortRange.maxY,
                parent.childYSortRange.quantizationBits, parent.childYSortRange.invertY);
            if (qRes.IsErr()) {
                return qRes.GetError();
            }
            qKey = qRes.Value();
        } else {
            const Result<float> proj = ComputeSortProjectionForMode(
                parent.childSortMode, parent.unitChildAxis, lf.anchorPos, lf.zDepth, lf.isOpaque,
                domain.hasDepthAttachment, static_cast<uint32_t>(i));
            if (proj.IsErr()) {
                return proj.GetError();
            }
            projVal = proj.Value();
        }
        uint32_t& dstPos = *m_childWriteOffsets.TryGet(parentSlot);
        ChildRef ref{};
        ref.isGroup = false;
        ref.targetIdx = static_cast<uint32_t>(i);
        ref.sortingLayer = lf.sortingLayer;
        ref.orderInLayer = lf.orderInLayer;
        ref.projection = projVal;
        ref.quantizedKey = qKey;
        ref.sourceOrder = lf.sourceOrder;
        ref.effectiveClipChainId = effectiveClip;
        *m_children.TryGet(dstPos++) = ref;
    }

    // Bottom-up iterative stable merge sort on each group's contiguous child span.
    for (size_t slot = 0u; slot < totalGroupSlots; ++slot) {
        const ResolvedGroup& rg = *m_groups.TryGet(slot);
        const size_t count = rg.childCount;
        if (count <= 1u) {
            continue;
        }
        ChildRef* baseSrc = m_children.Data() + rg.firstChild;
        ChildRef* baseDst = m_mergeScratch.Data() + rg.firstChild;
        ChildRef* src = baseSrc;
        ChildRef* dst = baseDst;
        bool swapped = false;
        const SortingMode2D childMode = rg.childSortMode;

        for (size_t width = 1u; width < count;) {
            for (size_t left = 0u; left < count;) {
                const size_t mid = (width < count - left) ? (left + width) : count;
                const size_t right = (width < count - mid) ? (mid + width) : count;
                size_t a = left;
                size_t b = mid;
                size_t out = left;
                while (a < mid && b < right) {
                    if (ChildBefore(src[b], src[a], childMode)) {
                        dst[out++] = src[b++];
                    } else {
                        dst[out++] = src[a++];
                    }
                }
                while (a < mid) {
                    dst[out++] = src[a++];
                }
                while (b < right) {
                    dst[out++] = src[b++];
                }
                left = right;
            }
            ChildRef* tmp = src;
            src = dst;
            dst = tmp;
            swapped = !swapped;
            if (width > count / 2u) {
                break;
            }
            width *= 2u;
        }
        if (swapped) {
            std::memcpy(baseSrc, baseDst, count * sizeof(ChildRef));
        }
        // Reject exact duplicate SourceOrderKey2D among any visible siblings in the same container (order-mask.md §2).
        for (size_t k = 1u; k < count; ++k) {
            if (baseSrc[k - 1u].sourceOrder == baseSrc[k].sourceOrder) {
                return MakeSortError(ErrorCode::InvalidArgument,
                                     "duplicate full SourceOrderKey2D among sibling children in SortingDomain2D",
                                     static_cast<uint32_t>(slot));
            }
        }
    }

    // Iterative DFS traversal from virtual root 0 -> emit ordered entries & segments.
    if (!EnsureCap(m_dfsStack, static_cast<size_t>(maxDepthLimit) + 2u)) {
        return MakeSortError(ErrorCode::OutOfMemory, "DFS stack reserve failed", 6u);
    }
    (void)m_dfsStack.TryPushBack(StackFrame{0u, 0u});
    uint32_t nextSeq = 1u;
    uint64_t orderHash = UINT64_C(0x534F525447525031);

    while (!m_dfsStack.IsEmpty()) {
        if (static_cast<uint32_t>(m_dfsStack.Size()) > m_maxObservedDepth) {
            m_maxObservedDepth = static_cast<uint32_t>(m_dfsStack.Size());
        }
        StackFrame& top = *m_dfsStack.TryGet(m_dfsStack.Size() - 1u);
        const ResolvedGroup& grp = *m_groups.TryGet(top.groupSlot);
        if (top.cursor >= grp.childCount) {
            m_dfsStack.PopBack();
            continue;
        }
        const ChildRef& child = *m_children.TryGet(static_cast<size_t>(grp.firstChild) + top.cursor);
        top.cursor += 1u;

        if (child.isGroup) {
            if (m_dfsStack.Size() >= static_cast<size_t>(maxDepthLimit) + 1u) {
                return MakeSortError(ErrorCode::OutOfCapacity, "DFS stack exceeded maxGroupDepth", child.targetIdx);
            }
            (void)m_dfsStack.TryPushBack(StackFrame{child.targetIdx, 0u});
        } else {
            const SortingLeafItem2D& lf = leaves[child.targetIdx];
            OrderedDrawEntry2D entry{};
            entry.orderedSeq = nextSeq++;
            entry.itemIndex = lf.itemIndex;
            entry.effectiveGroupId = grp.groupId;
            entry.effectiveClipChainId = child.effectiveClipChainId;
            entry.effectiveLayer = child.sortingLayer;
            entry.effectiveOrder = child.orderInLayer;
            entry.computedProjection = child.projection;
            entry.quantizedSortKey = child.quantizedKey;
            entry.sourceOrder = lf.sourceOrder;
            entry.maskInteraction = lf.maskInteraction;
            const uint32_t entryPos = static_cast<uint32_t>(m_orderedEntries.Size());
            (void)m_orderedEntries.TryPushBack(entry);

            const uint64_t words[4] = {
                entry.sourceOrder.creationOrder,
                (static_cast<uint64_t>(entry.sourceOrder.componentLocalOrder) << 32u) |
                    static_cast<uint64_t>(entry.sourceOrder.partOrder),
                (static_cast<uint64_t>(entry.effectiveGroupId) << 32u) |
                    static_cast<uint64_t>(entry.effectiveClipChainId),
                (static_cast<uint64_t>(entry.itemIndex) << 32u) | static_cast<uint64_t>(entry.orderedSeq),
            };
            orderHash = Hash64(words, sizeof(words), orderHash);

            // Extend current segment or open a new segment on group/clip/mode boundary.
            const bool canExtend = !m_segments.IsEmpty() &&
                                   m_segments.TryGet(m_segments.Size() - 1u)->effectiveGroupId == entry.effectiveGroupId &&
                                   m_segments.TryGet(m_segments.Size() - 1u)->effectiveClipChainId ==
                                       entry.effectiveClipChainId &&
                                   m_segments.TryGet(m_segments.Size() - 1u)->sortMode == grp.childSortMode;
            if (canExtend) {
                OrderedSegment2D& seg = *m_segments.TryGet(m_segments.Size() - 1u);
                seg.entryCount += 1u;
                seg.lastSeq = entry.orderedSeq;
            } else {
                if (!EnsureCap(m_segments, m_segments.Size() + 1u)) {
                    return MakeSortError(ErrorCode::OutOfMemory, "ordered segments growth failed", 7u);
                }
                OrderedSegment2D seg{};
                seg.firstEntry = entryPos;
                seg.entryCount = 1u;
                seg.firstSeq = entry.orderedSeq;
                seg.lastSeq = entry.orderedSeq;
                seg.effectiveGroupId = entry.effectiveGroupId;
                seg.effectiveClipChainId = entry.effectiveClipChainId;
                seg.sortMode = grp.childSortMode;
                seg.canvasId = domain.canvasId;
                seg.viewportId = domain.viewportId;
                (void)m_segments.TryPushBack(seg);
            }
        }
    }

    m_orderHash = orderHash;
    return Result<void>::Success();
}

} // namespace nova::render
