#pragma once

#include <cmath>
#include <cstdint>

#include "spine_2d_types.hpp"

namespace nova::spine_2d {

// ---------------------------------------------------------------------------
// V06 Sorting Group & Slot Interleaving Engine (order-mask.md §2–§3)
// ---------------------------------------------------------------------------

enum class SpineSortMode : uint8_t {
    NormalPainterOrder = 0,
    AxialProjection = 1,
    TransparentDepth = 2,
    ExplicitOpaqueDepth = 3,
};

enum class SpineSortNodeKind : uint8_t {
    Group = 0,
    Leaf = 1,
};

struct SpineSortKey {
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    float projection = 0.0f;
    SpineStableSourceKey sourceOrder{};

    // Strict weak / total order per order-mask.md §2:
    // (layerRank, orderInLayer, projection, creationOrder, componentLocalOrder, partOrder).
    // Negative zero is normalized to +0.0f before comparison; non-finite values rejected upstream.
    [[nodiscard]] static float NormalizeZero(float v) noexcept { return v == 0.0f ? 0.0f : v; }

    [[nodiscard]] bool operator<(const SpineSortKey& other) const noexcept {
        if (layerRank != other.layerRank) {
            return layerRank < other.layerRank;
        }
        if (orderInLayer != other.orderInLayer) {
            return orderInLayer < other.orderInLayer;
        }
        const float pa = NormalizeZero(projection);
        const float pb = NormalizeZero(other.projection);
        if (pa != pb) {
            return pa < pb;
        }
        return sourceOrder < other.sourceOrder;
    }

    [[nodiscard]] bool operator==(const SpineSortKey& other) const noexcept {
        return layerRank == other.layerRank && orderInLayer == other.orderInLayer &&
               NormalizeZero(projection) == NormalizeZero(other.projection) && sourceOrder == other.sourceOrder;
    }
};

struct SpineSortNodeDesc {
    uint32_t nodeId = 0;       // 0 is reserved for virtual root
    uint32_t parentNodeId = 0; // 0 = virtual root
    SpineSortNodeKind kind = SpineSortNodeKind::Leaf;
    SpineSortMode childSortMode = SpineSortMode::NormalPainterOrder;
    Vec2 sortAxis{0.0f, 1.0f}; // Used when childSortMode == AxialProjection
    Vec2 worldAnchor{};        // Center / pivot / foot anchor (never inferred from trimmed mesh)
    float zDepth = 0.0f;       // [0, 1] when depth-sorted
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    SpineStableSourceKey sourceOrder{};
    bool enabled = true;
    bool sortAtRoot = false;
    bool visible = true;
    uint64_t payloadTag = 0; // Leaf identity tag (e.g., AC, AT, AW, AH, G, BC, ...)
};

struct SpineResolvedDrawOrderItem {
    uint32_t sequenceNumber = 0; // 1-based monotonic draw sequence within domain
    uint32_t nodeId = 0;
    uint64_t payloadTag = 0;
    SpineSortKey sortKey{};
    uint32_t effectiveParentGroupId = 0;
};

// Evaluates a single sorting domain's group tree using iterative bottom-up merge sort
// (order-mask.md §3). Completely independent of input submission order (out-of-order
// worker returns yield identical output). Rejects cycles, duplicate complete source keys,
// zero-length sort axes, and non-finite inputs.
class SpineSortingDomain {
public:
    static constexpr uint32_t kMaxTreeDepth = 64u;

    explicit SpineSortingDomain(AllocatorContext allocator) noexcept
        : m_allocator(allocator), m_nodes(allocator), m_effectiveParent(allocator), m_computedKeys(allocator),
          m_childCounts(allocator), m_childOffsets(allocator), m_childCursor(allocator), m_children(allocator),
          m_scratch(allocator) {}

    [[nodiscard]] Result<void> Reserve(uint32_t maxNodes) noexcept {
        const size_t n = static_cast<size_t>(maxNodes) + 1u;
        if (!m_nodes.Reserve(n) || !m_effectiveParent.Reserve(n) || !m_computedKeys.Reserve(n) ||
            !m_childCounts.Reserve(n) || !m_childOffsets.Reserve(n) || !m_childCursor.Reserve(n) ||
            !m_children.Reserve(n) || !m_scratch.Reserve(n)) {
            return Result<void>::Failure(
                MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve SpineSortingDomain"), 1));
        }
        return Result<void>::Success();
    }

    [[nodiscard]] Result<void> Resolve(SpineSortMode rootSortMode,
                                       Vec2 rootSortAxis,
                                       Span<const SpineSortNodeDesc> inputNodes,
                                       Array<SpineResolvedDrawOrderItem>& outOrdered) noexcept {
        outOrdered.Clear();

        if (rootSortMode == SpineSortMode::AxialProjection) {
            Vec2 normalizedAxis{};
            if (!rootSortAxis.TryNormalize(normalizedAxis)) {
                return Result<void>::Failure(MakeSpineError(
                    ErrorCode::InvalidArgument, StringView("root sort axis is zero or non-finite"), 1));
            }
            rootSortAxis = normalizedAxis;
        }

        const size_t totalNodes = inputNodes.Size() + 1u;
        if (totalNodes > m_nodes.Capacity()) {
            const Result<void> res = Reserve(static_cast<uint32_t>(inputNodes.Size()));
            if (res.IsErr()) {
                return res;
            }
        }
        if (outOrdered.Capacity() < inputNodes.Size()) {
            if (!outOrdered.Reserve(inputNodes.Size())) {
                return Result<void>::Failure(
                    MakeSpineError(ErrorCode::OutOfMemory, StringView("failed to reserve resolved draw list"), 2));
            }
        }

        m_nodes.Clear();
        m_effectiveParent.Clear();
        m_computedKeys.Clear();
        m_childCounts.Clear();
        m_childOffsets.Clear();
        m_childCursor.Clear();
        m_children.Clear();
        m_scratch.Clear();

        // Index 0 is the virtual root of this canvas/domain.
        SpineSortNodeDesc virtualRoot{};
        virtualRoot.nodeId = 0;
        virtualRoot.parentNodeId = 0;
        virtualRoot.kind = SpineSortNodeKind::Group;
        virtualRoot.childSortMode = rootSortMode;
        virtualRoot.sortAxis = rootSortAxis;
        virtualRoot.enabled = true;
        virtualRoot.visible = true;
        (void)m_nodes.TryPushBack(virtualRoot);

        // Copy nodes and validate IDs, axes, anchors, and duplicate source keys.
        for (size_t i = 0; i < inputNodes.Size(); ++i) {
            SpineSortNodeDesc desc = inputNodes[i];
            if (desc.nodeId == 0u) {
                return Result<void>::Failure(MakeSpineError(
                    ErrorCode::InvalidArgument, StringView("nodeId 0 is reserved for virtual root"),
                    static_cast<uint32_t>(i)));
            }
            if (!desc.worldAnchor.IsFinite() || !IsFiniteFloat(desc.zDepth)) {
                return Result<void>::Failure(MakeSpineError(
                    ErrorCode::InvalidArgument, StringView("non-finite anchor or zDepth in sort node"),
                    static_cast<uint32_t>(i)));
            }
            if (desc.kind == SpineSortNodeKind::Group && desc.childSortMode == SpineSortMode::AxialProjection) {
                Vec2 normAxis{};
                if (!desc.sortAxis.TryNormalize(normAxis)) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::InvalidArgument, StringView("group sort axis is zero or non-finite"),
                        static_cast<uint32_t>(i)));
                }
                desc.sortAxis = normAxis;
            }
            // Reject duplicate nodeId or duplicate complete sourceOrder key.
            for (size_t j = 1; j < m_nodes.Size(); ++j) {
                if (m_nodes[j].nodeId == desc.nodeId) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::DuplicateKey, StringView("duplicate sort nodeId"), desc.nodeId));
                }
                if (m_nodes[j].sourceOrder == desc.sourceOrder) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::DuplicateKey, StringView("duplicate complete sourceOrder key"), desc.nodeId));
                }
            }
            (void)m_nodes.TryPushBack(desc);
        }

        // Helper lambda to map nodeId -> dense index in m_nodes.
        auto findIndex = [&](uint32_t nodeId) noexcept -> uint32_t {
            if (nodeId == 0u) {
                return 0u;
            }
            for (uint32_t idx = 1u; idx < static_cast<uint32_t>(m_nodes.Size()); ++idx) {
                if (m_nodes[idx].nodeId == nodeId) {
                    return idx;
                }
            }
            return UINT32_MAX;
        };

        // Initialize parallel arrays.
        for (size_t i = 0; i < totalNodes; ++i) {
            (void)m_effectiveParent.TryPushBack(0u);
            (void)m_computedKeys.TryPushBack(SpineSortKey{});
            (void)m_childCounts.TryPushBack(0u);
            (void)m_childOffsets.TryPushBack(0u);
            (void)m_childCursor.TryPushBack(0u);
        }

        // Validate parent graph is acyclic and compute effective sorting parent
        // (disabled groups promote children to nearest enabled ancestor;
        //  sortAtRoot promotes the branch directly to virtual root 0).
        for (uint32_t i = 1u; i < static_cast<uint32_t>(totalNodes); ++i) {
            uint32_t cur = i;
            uint32_t hops = 0u;
            while (cur != 0u) {
                const uint32_t parentIdx = findIndex(m_nodes[cur].parentNodeId);
                if (parentIdx == UINT32_MAX) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::MissingDependency, StringView("sort node references missing parent"),
                        m_nodes[cur].nodeId));
                }
                if (parentIdx == i || hops >= kMaxTreeDepth || hops >= static_cast<uint32_t>(totalNodes)) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::CyclicDependency, StringView("cycle or excessive depth in sorting group tree"),
                        m_nodes[i].nodeId));
                }
                if (parentIdx != 0u && m_nodes[parentIdx].kind != SpineSortNodeKind::Group) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::InvalidArgument, StringView("sort node parent is not a group"),
                        m_nodes[i].nodeId));
                }
                cur = parentIdx;
                ++hops;
            }

            // Compute effective sorting parent.
            if (m_nodes[i].sortAtRoot) {
                m_effectiveParent[i] = 0u;
            } else {
                uint32_t p = findIndex(m_nodes[i].parentNodeId);
                while (p != 0u && !m_nodes[p].enabled) {
                    p = findIndex(m_nodes[p].parentNodeId);
                }
                m_effectiveParent[i] = p;
            }
        }

        // Compute sort keys and count children per effective parent.
        for (uint32_t i = 1u; i < static_cast<uint32_t>(totalNodes); ++i) {
            // Disabled groups are transparent (their children were promoted to ancestors).
            if (m_nodes[i].kind == SpineSortNodeKind::Group && !m_nodes[i].enabled) {
                continue;
            }
            if (m_nodes[i].kind == SpineSortNodeKind::Leaf && !m_nodes[i].visible) {
                continue;
            }
            const uint32_t parentIdx = m_effectiveParent[i];
            const SpineSortNodeDesc& parent = m_nodes[parentIdx];
            const SpineSortNodeDesc& node = m_nodes[i];

            SpineSortKey key{};
            key.layerRank = node.layerRank;
            key.orderInLayer = node.orderInLayer;
            key.sourceOrder = node.sourceOrder;
            switch (parent.childSortMode) {
                case SpineSortMode::NormalPainterOrder:
                    key.projection = 0.0f;
                    break;
                case SpineSortMode::AxialProjection: {
                    const float proj = node.worldAnchor.Dot(parent.sortAxis);
                    if (!IsFiniteFloat(proj)) {
                        return Result<void>::Failure(MakeSpineError(
                            ErrorCode::Overflow, StringView("non-finite axial projection"), node.nodeId));
                    }
                    key.projection = SpineSortKey::NormalizeZero(proj);
                    break;
                }
                case SpineSortMode::TransparentDepth:
                    key.projection = SpineSortKey::NormalizeZero(-node.zDepth);
                    break;
                case SpineSortMode::ExplicitOpaqueDepth:
                    key.projection = SpineSortKey::NormalizeZero(node.zDepth);
                    break;
            }
            m_computedKeys[i] = key;
            ++m_childCounts[parentIdx];
        }

        // Prefix sum for child spans.
        uint32_t runningOffset = 0u;
        for (uint32_t i = 0u; i < static_cast<uint32_t>(totalNodes); ++i) {
            m_childOffsets[i] = runningOffset;
            m_childCursor[i] = runningOffset;
            runningOffset += m_childCounts[i];
        }

        for (uint32_t k = 0u; k < runningOffset; ++k) {
            (void)m_children.TryPushBack(0u);
            (void)m_scratch.TryPushBack(0u);
        }

        // Fill children arrays.
        for (uint32_t i = 1u; i < static_cast<uint32_t>(totalNodes); ++i) {
            if (m_nodes[i].kind == SpineSortNodeKind::Group && !m_nodes[i].enabled) {
                continue;
            }
            if (m_nodes[i].kind == SpineSortNodeKind::Leaf && !m_nodes[i].visible) {
                continue;
            }
            const uint32_t p = m_effectiveParent[i];
            const uint32_t dst = m_childCursor[p]++;
            m_children[dst] = i;
        }

        // Iterative bottom-up stable merge sort per group's child span (order-mask.md §3).
        for (uint32_t g = 0u; g < static_cast<uint32_t>(totalNodes); ++g) {
            const uint32_t count = m_childCounts[g];
            if (count <= 1u) {
                continue;
            }
            const uint32_t base = m_childOffsets[g];
            uint32_t* src = m_children.Data() + base;
            uint32_t* dst = m_scratch.Data() + base;
            bool resultInScratch = false;

            for (uint32_t width = 1u; width < count;) {
                for (uint32_t leftStart = 0u; leftStart < count;) {
                    const uint32_t mid = (count - leftStart > width) ? (leftStart + width) : count;
                    const uint32_t rightEnd = (count - mid > width) ? (mid + width) : count;

                    uint32_t l = leftStart;
                    uint32_t r = mid;
                    uint32_t out = leftStart;
                    while (l < mid && r < rightEnd) {
                        // Stable: right goes first ONLY if strict less(right, left).
                        if (m_computedKeys[src[r]] < m_computedKeys[src[l]]) {
                            dst[out++] = src[r++];
                        } else {
                            dst[out++] = src[l++];
                        }
                    }
                    while (l < mid) {
                        dst[out++] = src[l++];
                    }
                    while (r < rightEnd) {
                        dst[out++] = src[r++];
                    }
                    leftStart = rightEnd;
                }
                uint32_t* tmp = src;
                src = dst;
                dst = tmp;
                resultInScratch = !resultInScratch;

                if (width > count / 2u) {
                    break;
                }
                width *= 2u;
            }

            if (resultInScratch) {
                std::memcpy(m_children.Data() + base, m_scratch.Data() + base,
                            static_cast<size_t>(count) * sizeof(uint32_t));
            }
        }

        // Explicit stack DFS traversal (no recursion, bounded by kMaxTreeDepth).
        struct StackFrame {
            uint32_t groupIdx = 0;
            uint32_t nextChild = 0;
            uint32_t endChild = 0;
        };
        FixedArray<StackFrame, kMaxTreeDepth> stack{};
        uint32_t stackDepth = 0u;
        stack[stackDepth++] = StackFrame{0u, m_childOffsets[0], m_childOffsets[0] + m_childCounts[0]};

        uint32_t drawSeq = 0u;
        while (stackDepth > 0u) {
            StackFrame& top = stack[stackDepth - 1u];
            if (top.nextChild >= top.endChild) {
                --stackDepth;
                continue;
            }
            const uint32_t childIdx = m_children[top.nextChild++];
            const SpineSortNodeDesc& child = m_nodes[childIdx];
            if (child.kind == SpineSortNodeKind::Group) {
                if (stackDepth >= kMaxTreeDepth) {
                    return Result<void>::Failure(MakeSpineError(
                        ErrorCode::OutOfCapacity, StringView("sorting group stack depth exceeded"), child.nodeId));
                }
                stack[stackDepth++] =
                    StackFrame{childIdx, m_childOffsets[childIdx], m_childOffsets[childIdx] + m_childCounts[childIdx]};
            } else {
                SpineResolvedDrawOrderItem item{};
                item.sequenceNumber = ++drawSeq;
                item.nodeId = child.nodeId;
                item.payloadTag = child.payloadTag;
                item.sortKey = m_computedKeys[childIdx];
                item.effectiveParentGroupId = m_nodes[m_effectiveParent[childIdx]].nodeId;
                (void)outOrdered.TryPushBack(item);
            }
        }

        return Result<void>::Success();
    }

private:
    AllocatorContext m_allocator{};
    Array<SpineSortNodeDesc> m_nodes;
    Array<uint32_t> m_effectiveParent;
    Array<SpineSortKey> m_computedKeys;
    Array<uint32_t> m_childCounts;
    Array<uint32_t> m_childOffsets;
    Array<uint32_t> m_childCursor;
    Array<uint32_t> m_children;
    Array<uint32_t> m_scratch;
};

} // namespace nova::spine_2d
