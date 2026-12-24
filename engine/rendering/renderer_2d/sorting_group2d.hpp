#pragma once

#include <cstddef>
#include <cstdint>

#include "draw_types.hpp"
#include "math/vec2.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"

namespace nova::render {

// Full deterministic source-order tuple (order-mask.md §2, V06).
// Independent of visible-list compaction or worker completion order.
struct SourceOrderKey2D {
    uint64_t creationOrder = 0u;
    uint32_t componentLocalOrder = 0u;
    uint32_t partOrder = 0u;

    [[nodiscard]] constexpr bool operator==(const SourceOrderKey2D& other) const noexcept {
        return creationOrder == other.creationOrder && componentLocalOrder == other.componentLocalOrder &&
               partOrder == other.partOrder;
    }
    [[nodiscard]] constexpr bool operator!=(const SourceOrderKey2D& other) const noexcept { return !(*this == other); }
    [[nodiscard]] constexpr bool operator<(const SourceOrderKey2D& other) const noexcept {
        if (creationOrder != other.creationOrder) {
            return creationOrder < other.creationOrder;
        }
        if (componentLocalOrder != other.componentLocalOrder) {
            return componentLocalOrder < other.componentLocalOrder;
        }
        return partOrder < other.partOrder;
    }
};

struct SortAxis2D {
    float x = 0.0f;
    float y = 1.0f;
};

// Normalizes (x, y) to a unit axis vector, normalizing -0.0f to +0.0f.
// Rejects non-finite inputs and zero-length axes (order-mask.md §2).
[[nodiscard]] Result<SortAxis2D> NormalizeSortAxis2D(float x, float y) noexcept;

// Computes finite dot(anchor, unitAxis) with -0.0f normalized to +0.0f.
[[nodiscard]] Result<float> ComputeAxialProjection2D(Vec2 anchor, SortAxis2D unitAxis) noexcept;

// Default and maximum bit widths for quantized monotonic sort keys.
inline constexpr uint32_t kDefaultYSortQuantizationBits = 24u;
inline constexpr uint32_t kMaxSortQuantizationBits = 32u;

// Range and precision configuration for deterministic quantized Y-sorting.
struct YSortRange2D {
    float minY = -10000.0f;
    float maxY = 10000.0f;
    uint32_t quantizationBits = kDefaultYSortQuantizationBits;
    bool invertY = false;
};

// Validates a YSortRange2D (finite minY/maxY, minY < maxY, quantizationBits in [1, 32]).
[[nodiscard]] Result<void> ValidateYSortRange2D(const YSortRange2D& range) noexcept;

// Maps a finite scalar monotonically into an unsigned quantized integer sort key in
// [0, (1 << quantizationBits) - 1] (or [0, UINT32_MAX] when quantizationBits == 32).
// Finite values outside [minValue, maxValue] clamp to the endpoints.
// When invert is true, returns maxKey - key (exact order reversal).
// Rejects NaN/Inf inputs, minValue >= maxValue, or quantizationBits outside [1, 32] fail-closed.
[[nodiscard]] Result<uint32_t> ComputeQuantizedSortKey(
    float value, float minValue, float maxValue,
    uint32_t quantizationBits = kDefaultYSortQuantizationBits, bool invert = false) noexcept;

// Maps finite worldY in [minY, maxY] monotonically into a deterministic quantized integer
// sort key (default 24-bit precision) for isometric / top-down 2D depth sorting without
// floating-point comparison instability. Rejects NaN/Inf or minY >= maxY fail-closed.
[[nodiscard]] Result<uint32_t> ComputeYSortKey(float worldY, float minY, float maxY,
                                               bool invertY = false) noexcept;

// Deterministic total-order composite sort key combining SortingGroup2D layer/order,
// quantized Y-sort key, and full SourceOrderKey2D submission/entity tie-breaking.
// primaryKey bit layout (unsigned order-preserving):
//   [63..48]: biased sortingLayer (int16_t ^ 0x8000)
//   [47..32]: biased orderInLayer (int16_t ^ 0x8000)
//   [31..0] : quantizedSortKey    (uint32_t)
struct ComposedSortKey2D {
    uint64_t primaryKey = 0u;
    SourceOrderKey2D tieBreaker{};

    [[nodiscard]] constexpr int16_t SortingLayer() const noexcept {
        return static_cast<int16_t>(static_cast<uint16_t>((primaryKey >> 48u) & 0xFFFFu) ^ 0x8000u);
    }
    [[nodiscard]] constexpr int16_t OrderInLayer() const noexcept {
        return static_cast<int16_t>(static_cast<uint16_t>((primaryKey >> 32u) & 0xFFFFu) ^ 0x8000u);
    }
    [[nodiscard]] constexpr uint32_t QuantizedKey() const noexcept {
        return static_cast<uint32_t>(primaryKey & 0xFFFFFFFFu);
    }

    [[nodiscard]] constexpr bool operator==(const ComposedSortKey2D& other) const noexcept {
        return primaryKey == other.primaryKey && tieBreaker == other.tieBreaker;
    }
    [[nodiscard]] constexpr bool operator!=(const ComposedSortKey2D& other) const noexcept {
        return !(*this == other);
    }
    [[nodiscard]] constexpr bool operator<(const ComposedSortKey2D& other) const noexcept {
        if (primaryKey != other.primaryKey) {
            return primaryKey < other.primaryKey;
        }
        return tieBreaker < other.tieBreaker;
    }
    [[nodiscard]] constexpr bool operator<=(const ComposedSortKey2D& other) const noexcept {
        return !(other < *this);
    }
    [[nodiscard]] constexpr bool operator>(const ComposedSortKey2D& other) const noexcept {
        return other < *this;
    }
    [[nodiscard]] constexpr bool operator>=(const ComposedSortKey2D& other) const noexcept {
        return !(*this < other);
    }
};

// Packs signed sortingLayer (int16_t), signed orderInLayer (int16_t), and unsigned
// quantizedSortKey (uint32_t) into a single order-preserving uint64_t primary sort key.
[[nodiscard]] constexpr uint64_t PackSortingGroupPrimaryKey(int16_t sortingLayer, int16_t orderInLayer,
                                                            uint32_t quantizedSortKey) noexcept {
    const uint64_t biasedLayer = static_cast<uint64_t>(static_cast<uint16_t>(sortingLayer) ^ 0x8000u);
    const uint64_t biasedOrder = static_cast<uint64_t>(static_cast<uint16_t>(orderInLayer) ^ 0x8000u);
    return (biasedLayer << 48u) | (biasedOrder << 32u) | static_cast<uint64_t>(quantizedSortKey);
}

// Composes a deterministic ComposedSortKey2D from SortingGroup layer/order, quantized Y key,
// and full SourceOrderKey2D tie-breaker so equal-Y sprites always order deterministically.
[[nodiscard]] constexpr ComposedSortKey2D ComposeSortingGroupKey(int16_t sortingLayer, int16_t orderInLayer,
                                                                 uint32_t quantizedSortKey,
                                                                 SourceOrderKey2D tieBreaker) noexcept {
    return ComposedSortKey2D{PackSortingGroupPrimaryKey(sortingLayer, orderInLayer, quantizedSortKey), tieBreaker};
}

// Overload accepting a flat submission/entity order (mapped to SourceOrderKey2D::creationOrder).
[[nodiscard]] constexpr ComposedSortKey2D ComposeSortingGroupKey(int16_t sortingLayer, int16_t orderInLayer,
                                                                 uint32_t quantizedSortKey,
                                                                 uint64_t submissionOrder,
                                                                 uint32_t componentLocalOrder = 0u,
                                                                 uint32_t partOrder = 0u) noexcept {
    return ComposedSortKey2D{PackSortingGroupPrimaryKey(sortingLayer, orderInLayer, quantizedSortKey),
                             SourceOrderKey2D{submissionOrder, componentLocalOrder, partOrder}};
}

// Computes a quantized worldY key and composes it with SortingGroup layer/order and
// deterministic SourceOrderKey2D tie-breaking (fail-closed on NaN/Inf/minY>=maxY).
[[nodiscard]] Result<ComposedSortKey2D> ComposeYSortKey(
    int16_t sortingLayer, int16_t orderInLayer, float worldY, float minY, float maxY, bool invertY,
    SourceOrderKey2D tieBreaker, uint32_t quantizationBits = kDefaultYSortQuantizationBits) noexcept;

enum class SortingMode2D : uint8_t {
    NormalPainterOrder = 0,
    LocalAxisProjection = 1,
    TransparentDepthBackToFront = 2,
    ExplicitDepthOpaqueFrontToBack = 3,
    ScreenCanvasPaintOrder = 4,
    QuantizedYSort = 5,
};

struct SortingDomainDesc2D {
    uint16_t canvasId = 1u;
    uint16_t viewportId = 1u;
    int32_t canvasOrder = kWorldCanvasDefaultOrder;
    uint32_t canvasCreateOrder = 0u;
    SortingMode2D rootSortMode = SortingMode2D::NormalPainterOrder;
    SortAxis2D rootAxis{0.0f, 1.0f};
    YSortRange2D rootYSortRange{};
    bool hasDepthAttachment = false;
    bool screenCanvasUI = false;
    uint32_t maxGroupDepth = 64u;
};

// Sorting group node (groupId == 0 is reserved for the domain's virtual root).
struct SortingGroupNode2D {
    uint32_t groupId = 0u;
    uint32_t parentGroupId = 0u;
    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;
    SortingMode2D childSortMode = SortingMode2D::NormalPainterOrder;
    SortAxis2D childAxis{0.0f, 1.0f};
    YSortRange2D childYSortRange{};
    Vec2 anchorPos{0.0f, 0.0f};
    float zDepth = 0.0f;
    SourceOrderKey2D sourceOrder{};
    uint32_t explicitClipChainId = 0u;
    bool enabled = true;
    bool sortAtRoot = false;
};

// Leaf item submitted into a SortingDomain2D.
struct SortingLeafItem2D {
    uint32_t itemIndex = 0u; // Index into Graphics2D::Items() or caller array
    uint32_t parentGroupId = 0u;
    int16_t sortingLayer = 0;
    int16_t orderInLayer = 0;
    Vec2 anchorPos{0.0f, 0.0f};
    float zDepth = 0.0f;
    SourceOrderKey2D sourceOrder{};
    uint32_t explicitClipChainId = 0u;
    uint8_t maskInteraction = 0u;
    bool isOpaque = false;
    bool visible = true;
};

// Composes a deterministic Y-sort key directly from a SortingGroupNode2D's layer/order and anchorPos.y.
[[nodiscard]] Result<ComposedSortKey2D> ComposeSortingGroupYSortKey(
    const SortingGroupNode2D& group, float minY, float maxY, bool invertY = false,
    uint32_t quantizationBits = kDefaultYSortQuantizationBits) noexcept;

// Composes a deterministic Y-sort key directly from a SortingLeafItem2D's layer/order and anchorPos.y.
[[nodiscard]] Result<ComposedSortKey2D> ComposeSortingLeafYSortKey(
    const SortingLeafItem2D& leaf, float minY, float maxY, bool invertY = false,
    uint32_t quantizationBits = kDefaultYSortQuantizationBits) noexcept;

// Single resolved ordered draw entry produced by SortingDomain2D::BuildPlan.
struct OrderedDrawEntry2D {
    uint32_t orderedSeq = 0u; // Strictly increasing 1..N within domain
    uint32_t itemIndex = 0u;
    uint32_t effectiveGroupId = 0u;
    uint32_t effectiveClipChainId = 0u;
    int16_t effectiveLayer = 0;
    int16_t effectiveOrder = 0;
    float computedProjection = 0.0f;
    uint32_t quantizedSortKey = 0u;
    SourceOrderKey2D sourceOrder{};
    uint8_t maskInteraction = 0u;
};

// Contiguous segment within an OrderedDrawPlan2D sharing group/clip/mode boundaries.
struct OrderedSegment2D {
    uint32_t firstEntry = 0u;
    uint32_t entryCount = 0u;
    uint32_t firstSeq = 0u;
    uint32_t lastSeq = 0u;
    uint32_t effectiveGroupId = 0u;
    uint32_t effectiveClipChainId = 0u;
    SortingMode2D sortMode = SortingMode2D::NormalPainterOrder;
    uint16_t canvasId = 0u;
    uint16_t viewportId = 0u;
    bool physicalPassBoundaryBefore = false;
};

// Immutable view of a built ordered plan passed directly to Batcher2D::CompileOrdered.
struct OrderedDrawPlanView2D {
    SortingDomainDesc2D domain{};
    Span<const OrderedDrawEntry2D> entries{};
    Span<const OrderedSegment2D> segments{};
    uint64_t orderHash = 0u;
};

// Validates an OrderedDrawPlanView2D (contiguous non-overlapping segments, strictly monotonic orderedSeq).
[[nodiscard]] Result<void> ValidateOrderedDrawPlan2D(const OrderedDrawPlanView2D& plan,
                                                     size_t sourceItemCount) noexcept;

// Hierarchical SortingGroup tree + iterative bottom-up merge sorter (order-mask.md §2-3, V06).
// Pre-allocates scratch workspace and performs zero recursion or per-element heap allocations.
class SortingDomain2D {
public:
    SortingDomain2D() noexcept = default;
    ~SortingDomain2D() = default;
    SortingDomain2D(const SortingDomain2D&) = delete;
    SortingDomain2D& operator=(const SortingDomain2D&) = delete;

    [[nodiscard]] Result<void> Initialize(AllocatorContext allocator, size_t initialGroupCapacity = 256u,
                                          size_t initialItemCapacity = 4096u) noexcept;
    void Reset() noexcept;

    [[nodiscard]] Result<void> BuildPlan(const SortingDomainDesc2D& domain, Span<const SortingGroupNode2D> groups,
                                         Span<const SortingLeafItem2D> leaves) noexcept;

    [[nodiscard]] OrderedDrawPlanView2D View() const noexcept {
        return OrderedDrawPlanView2D{m_domain, m_orderedEntries.AsSpan(), m_segments.AsSpan(), m_orderHash};
    }
    [[nodiscard]] Span<const OrderedDrawEntry2D> Entries() const noexcept { return m_orderedEntries.AsSpan(); }
    [[nodiscard]] Span<const OrderedSegment2D> Segments() const noexcept { return m_segments.AsSpan(); }
    [[nodiscard]] uint64_t OrderHash() const noexcept { return m_orderHash; }
    [[nodiscard]] uint32_t MaxObservedDepth() const noexcept { return m_maxObservedDepth; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

private:
    struct ResolvedGroup {
        uint32_t groupId = 0u;
        uint32_t effectiveParentIdx = 0u; // 0 = virtual root, 1..G = group index + 1
        uint32_t effectiveClipChainId = 0u;
        int16_t sortingLayer = 0;
        int16_t orderInLayer = 0;
        SortingMode2D childSortMode = SortingMode2D::NormalPainterOrder;
        SortAxis2D unitChildAxis{0.0f, 1.0f};
        YSortRange2D childYSortRange{};
        Vec2 anchorPos{0.0f, 0.0f};
        float zDepth = 0.0f;
        SourceOrderKey2D sourceOrder{};
        uint32_t firstChild = 0u;
        uint32_t childCount = 0u;
        bool enabled = true;
        bool sortAtRoot = false;
    };

    struct ChildRef {
        bool isGroup = false;
        uint32_t targetIdx = 0u; // group slot (1..G) if isGroup, else leaf index in input leaves
        int16_t sortingLayer = 0;
        int16_t orderInLayer = 0;
        float projection = 0.0f;
        uint32_t quantizedKey = 0u;
        SourceOrderKey2D sourceOrder{};
        uint32_t effectiveClipChainId = 0u;
    };

    struct StackFrame {
        uint32_t groupSlot = 0u; // 0 = virtual root, 1..G = group index + 1
        uint32_t cursor = 0u;
    };

    [[nodiscard]] static bool ChildBefore(const ChildRef& a, const ChildRef& b, SortingMode2D mode) noexcept;

    AllocatorContext m_allocator{};
    SortingDomainDesc2D m_domain{};
    Array<ResolvedGroup> m_groups; // Slot 0 = virtual root, slots 1..G = input groups
    Array<uint8_t> m_visitState;
    Array<uint32_t> m_childCounts;
    Array<uint32_t> m_childWriteOffsets;
    Array<ChildRef> m_children;
    Array<ChildRef> m_mergeScratch;
    Array<StackFrame> m_dfsStack;
    Array<SourceOrderKey2D> m_leafKeysScratch;
    Array<SourceOrderKey2D> m_leafKeysMergeScratch;
    Array<OrderedDrawEntry2D> m_orderedEntries;
    Array<OrderedSegment2D> m_segments;
    uint64_t m_orderHash = 0u;
    uint32_t m_maxObservedDepth = 0u;
    bool m_initialized = false;
};

} // namespace nova::render
