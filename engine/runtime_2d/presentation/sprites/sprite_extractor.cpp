#include "sprite_extractor.hpp"
#include "sprite_extraction_scratch.hpp"
#include "sprite_geometry_scratch.hpp"

#include <cmath>

namespace nova::presentation::sprites {

namespace {

[[nodiscard]] Error MakeExtractError(ErrorCode code, const char* msg, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("P14.Extractor"), StringView(msg), pos};
}

[[nodiscard]] SpriteBatchSubmitResult MakeBatchFailure(ErrorCode code, const char* msg, uint32_t firstErrIdx = 0u,
                                                       uint64_t requiredCap = 0u) noexcept {
    SpriteBatchSubmitResult res{};
    res.acceptedCount = 0u;
    res.firstErrorIndex = firstErrIdx;
    res.requiredCapacity = requiredCap;
    res.error = MakeExtractError(code, msg, firstErrIdx);
    return res;
}

template <typename T>
[[nodiscard]] bool EnsureRoom(Array<T>& arr, size_t extra = 1u) noexcept {
    if (arr.Size() + extra <= arr.Capacity()) {
        return true;
    }
    const size_t cap = arr.Capacity();
    size_t next = cap == 0u ? 16u : cap * 2u;
    if (next < arr.Size() + extra) {
        next = arr.Size() + extra;
    }
    return arr.Reserve(next);
}

[[nodiscard]] bool IsFiniteTransform(const Transform2D& t) noexcept {
    return IsFiniteFloat(t.m00) && IsFiniteFloat(t.m01) && IsFiniteFloat(t.m02) && IsFiniteFloat(t.m10) &&
           IsFiniteFloat(t.m11) && IsFiniteFloat(t.m12);
}

// Inclusive AABB overlap test (touching edges retained, matches Graphics2D DRAW-06).
[[nodiscard]] bool BoundsOverlapInclusive(const Rect2& a, const Rect2& b) noexcept {
    if (a.IsEmpty() || b.IsEmpty() || !a.IsFinite() || !b.IsFinite()) {
        return false;
    }
    const Vec2 aEnd = a.End();
    const Vec2 bEnd = b.End();
    return a.position.x <= bEnd.x && b.position.x <= aEnd.x && a.position.y <= bEnd.y && b.position.y <= aEnd.y;
}

[[nodiscard]] Result<Vec2> ValidateAndNormalizeAxis(SpriteSortMode mode, Vec2 axis, uint32_t pos) noexcept {
    if (mode != SpriteSortMode::LocalAxis) {
        return Result<Vec2>(Vec2(0.0f, 1.0f));
    }
    Vec2 unit{};
    if (!axis.TryNormalize(unit, 1e-6f)) {
        return Result<Vec2>::Failure(
            MakeExtractError(ErrorCode::InvalidArgument, "LocalAxis sort requires finite non-zero axis", pos));
    }
    return Result<Vec2>(unit);
}

[[nodiscard]] Result<float> ComputeProjection(SpriteSortMode parentMode, Vec2 parentUnitAxis, Vec2 anchor,
                                              float zDepth, uint32_t pos) noexcept {
    if (!anchor.IsFinite() || !IsFiniteFloat(zDepth)) {
        return Result<float>::Failure(
            MakeExtractError(ErrorCode::InvalidArgument, "non-finite anchor or zDepth for projection", pos));
    }
    float proj = 0.0f;
    switch (parentMode) {
        case SpriteSortMode::NormalPainterOrder:
            proj = 0.0f;
            break;
        case SpriteSortMode::LocalAxis:
            proj = anchor.x * parentUnitAxis.x + anchor.y * parentUnitAxis.y;
            break;
        case SpriteSortMode::TransparentDepth:
            proj = -zDepth;
            break;
        case SpriteSortMode::OpaqueDepth:
            proj = zDepth;
            break;
    }
    if (!IsFiniteFloat(proj)) {
        return Result<float>::Failure(MakeExtractError(ErrorCode::InvalidArgument, "projection result non-finite", pos));
    }
    return Result<float>(NormalizeZeroFloat(proj));
}

struct SortTuple {
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    float projection = 0.0f;
    SourceOrderKey source{};

    [[nodiscard]] bool operator<(const SortTuple& o) const noexcept {
        if (layerRank != o.layerRank) {
            return layerRank < o.layerRank;
        }
        if (orderInLayer != o.orderInLayer) {
            return orderInLayer < o.orderInLayer;
        }
        if (projection != o.projection) {
            return projection < o.projection;
        }
        return source < o.source;
    }
};

struct InternalGroupNode {
    uint32_t groupId = 0u;
    uint32_t effectiveParentIdx = 0u; // Index into groups array (0 = virtual root)
    bool enabled = true;
    bool sortAtRoot = false;
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    SpriteSortMode sortMode = SpriteSortMode::NormalPainterOrder;
    Vec2 unitAxis{0.0f, 1.0f};
    Vec2 worldAnchor{0.0f, 0.0f};
    float zDepth = 0.0f;
    SourceOrderKey sourceOrder{};
    uint32_t effectiveClipStateId = 0u;

    uint32_t childFirst = 0u;
    uint32_t childCount = 0u;
    uint32_t childWriteCursor = 0u;
};

struct InternalLeaf {
    uint32_t effectiveParentIdx = 0u;
    uint32_t effectiveGroupId = 0u;
    int16_t layerRank = 0;
    int16_t orderInLayer = 0;
    float projection = 0.0f;
    SourceOrderKey sourceOrder{};

    uint32_t clipStateId = 0u;
    uint32_t stencilStateId = 0u;
    uint32_t orderBarrier = 0u;
    rhi::RenderPipelineHandle pipeline{};
    rhi::SamplerHandle sampler{};
    uint32_t materialBindingId = 0u;
    uint32_t paramPageId = 0u;
    uint8_t blendMode = 0u;

    SpriteGeometryPath geometryPath = SpriteGeometryPath::None;
    rhi::TextureHandle texture{};
    Rect2 worldBounds{};

    // Payload slices inside staged buffers:
    uint32_t firstInstance = 0u;
    uint32_t instanceCount = 0u;
    uint32_t firstVertex = 0u;
    uint32_t vertexCount = 0u;
    uint32_t firstIndex = 0u;
    uint32_t indexCount = 0u;
};

struct ChildEntry {
    bool isGroup = false;
    uint32_t index = 0u; // Group index in groups[] or leaf index in leaves[]
    SortTuple key{};
};

// Iterative bottom-up stable merge sort (zero STL, left wins on tie, overflow-checked width doubling,
// order-mask.md §3).
void StableMergeSortRange(ChildEntry* data, ChildEntry* scratch, uint32_t count) noexcept {
    if (count <= 1u) {
        return;
    }
    ChildEntry* src = data;
    ChildEntry* dst = scratch;
    uint32_t width = 1u;
    while (width < count) {
        uint32_t left = 0u;
        while (left < count) {
            const uint32_t mid = (width < count - left) ? (left + width) : count;
            const uint32_t right = (width < count - mid) ? (mid + width) : count;
            uint32_t i = left;
            uint32_t j = mid;
            uint32_t k = left;
            while (i < mid && j < right) {
                // Stable: right only wins if strictly less than left.
                if (src[j].key < src[i].key) {
                    dst[k++] = src[j++];
                } else {
                    dst[k++] = src[i++];
                }
            }
            while (i < mid) {
                dst[k++] = src[i++];
            }
            while (j < right) {
                dst[k++] = src[j++];
            }
            left = right;
        }
        ChildEntry* tmp = src;
        src = dst;
        dst = tmp;
        if (width > count / 2u) {
            break;
        }
        width *= 2u;
    }
    if (src != data) {
        for (uint32_t i = 0u; i < count; ++i) {
            data[i] = src[i];
        }
    }
}

[[nodiscard]] SpriteBatchBreakReason CompareSegmentState(const SpriteDrawSegment& seg,
                                                         const InternalLeaf& leaf) noexcept {
    if (seg.orderBarrier != leaf.orderBarrier) {
        return SpriteBatchBreakReason::OrderBarrier;
    }
    if (seg.clipStateId != leaf.clipStateId) {
        return SpriteBatchBreakReason::ClipState;
    }
    if (seg.stencilStateId != leaf.stencilStateId) {
        return SpriteBatchBreakReason::StencilState;
    }
    if (seg.pipeline != leaf.pipeline) {
        return SpriteBatchBreakReason::Pipeline;
    }
    const render::Draw2DKind leafKind = (leaf.geometryPath == SpriteGeometryPath::InstancedQuad48B)
                                            ? render::Draw2DKind::InstancedQuad48B
                                            : render::Draw2DKind::IndexedMesh20B;
    if (seg.kind != leafKind) {
        return SpriteBatchBreakReason::VertexLayout;
    }
    if (seg.materialBindingId != leaf.materialBindingId || seg.blendMode != leaf.blendMode) {
        return SpriteBatchBreakReason::Material;
    }
    if (seg.paramPageId != leaf.paramPageId) {
        return SpriteBatchBreakReason::ParamPage;
    }
    if (seg.sampler != leaf.sampler) {
        return SpriteBatchBreakReason::Sampler;
    }
    return SpriteBatchBreakReason::None;
}

[[nodiscard]] int32_t FindTextureSlotInSegment(const SpriteDrawSegment& seg, rhi::TextureHandle tex) noexcept {
    for (uint32_t i = 0u; i < seg.textureSlotCount; ++i) {
        if (seg.textureSlots[i] == tex) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

[[nodiscard]] Vec2 ComputeRequestAnchor(const SpriteDrawRequest& req, const Rect2& worldBounds) noexcept {
    if (req.hasAnchorOverride) {
        return req.anchorOverride;
    }
    switch (req.style.anchorMode) {
        case SpriteAnchorMode::Pivot:
            return Vec2(req.worldTransform.m02, req.worldTransform.m12);
        case SpriteAnchorMode::Center:
            return worldBounds.IsEmpty() ? Vec2(req.worldTransform.m02, req.worldTransform.m12) : worldBounds.Center();
        case SpriteAnchorMode::BottomCenter:
            return worldBounds.IsEmpty() ? Vec2(req.worldTransform.m02, req.worldTransform.m12)
                                         : Vec2(worldBounds.position.x + worldBounds.size.x * 0.5f,
                                                worldBounds.position.y + worldBounds.size.y);
    }
    return Vec2(req.worldTransform.m02, req.worldTransform.m12);
}

// Merge-sort SourceOrderKey array to check duplicates in O(N log N) without STL or hash overhead.
void SortSourceOrderKeys(SourceOrderKey* data, SourceOrderKey* scratch, size_t count) noexcept {
    if (count <= 1u) {
        return;
    }
    SourceOrderKey* src = data;
    SourceOrderKey* dst = scratch;
    size_t width = 1u;
    while (width < count) {
        size_t left = 0u;
        while (left < count) {
            const size_t mid = (width < count - left) ? (left + width) : count;
            const size_t right = (width < count - mid) ? (mid + width) : count;
            size_t i = left;
            size_t j = mid;
            size_t k = left;
            while (i < mid && j < right) {
                if (src[j] < src[i]) {
                    dst[k++] = src[j++];
                } else {
                    dst[k++] = src[i++];
                }
            }
            while (i < mid) {
                dst[k++] = src[i++];
            }
            while (j < right) {
                dst[k++] = src[j++];
            }
            left = right;
        }
        SourceOrderKey* tmp = src;
        src = dst;
        dst = tmp;
        if (width > count / 2u) {
            break;
        }
        width *= 2u;
    }
    if (src != data) {
        for (size_t i = 0u; i < count; ++i) {
            data[i] = src[i];
        }
    }
}

[[nodiscard]] Result<void> CheckDuplicateSourceKeys(Array<SourceOrderKey>& keys,
                                                    Array<SourceOrderKey>& scratch, bool reuse) noexcept {
    if (keys.Size() <= 1u) {
        return Result<void>::Success();
    }
    // Source keys are no longer needed in request order at this point.
    Array<SourceOrderKey> copy(keys.GetAllocator());
    auto& sorted = reuse ? keys : copy;
    if (!sorted.Reserve(keys.Size()) || !scratch.Reserve(keys.Size())) {
        return Result<void>::Failure(MakeExtractError(ErrorCode::OutOfMemory, "source key check alloc failed", 0u));
    }
    for (size_t i = 0u; i < keys.Size(); ++i) {
        if (!reuse) {
            (void)sorted.TryPushBack(keys[i]);
        }
        (void)scratch.TryPushBack(SourceOrderKey{});
    }
    SortSourceOrderKeys(sorted.Data(), scratch.Data(), sorted.Size());
    for (size_t i = 1u; i < sorted.Size(); ++i) {
        if (sorted[i] == sorted[i - 1u]) {
            return Result<void>::Failure(
                MakeExtractError(ErrorCode::DuplicateKey, "duplicate full SourceOrderKey rejected",
                                 static_cast<uint32_t>(i)));
        }
    }
    return Result<void>::Success();
}

} // namespace

namespace {

bool SameAllocator(AllocatorContext a, AllocatorContext b) noexcept {
    return a.instanceId == b.instanceId && a.state == b.state && a.allocate == b.allocate &&
           a.deallocate == b.deallocate;
}

void BindPlan(SpriteFramePlan& plan, AllocatorContext allocator) noexcept {
    plan.segments = Array<SpriteDrawSegment>(allocator);
    plan.orderedRecords = Array<SpriteOrderedDrawRecord>(allocator);
    plan.instances = Array<render::Instance2D>(allocator);
    plan.meshVertices = Array<render::Vertex2D>(allocator);
    plan.meshIndices16 = Array<uint16_t>(allocator);
    plan.meshIndices32 = Array<uint32_t>(allocator);
}

bool CanRecycle(const SpriteFramePlan& plan, AllocatorContext allocator) noexcept {
    return SameAllocator(plan.segments.GetAllocator(), allocator) &&
           SameAllocator(plan.orderedRecords.GetAllocator(), allocator) &&
           SameAllocator(plan.instances.GetAllocator(), allocator) &&
           SameAllocator(plan.meshVertices.GetAllocator(), allocator) &&
           SameAllocator(plan.meshIndices16.GetAllocator(), allocator) &&
           SameAllocator(plan.meshIndices32.GetAllocator(), allocator);
}

} // namespace

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4324) // SpriteGeometryOutput contains an aligned Instance2D.
#endif
struct SpriteExtractionStorage {
    explicit SpriteExtractionStorage(AllocatorContext alloc) noexcept
        : groups(alloc), rawParentIdx(alloc), sourceKeys(alloc), keyMerge(alloc), leaves(alloc),
          instances(alloc), vertices(alloc), indices(alloc), bounds(alloc), children(alloc),
          childMerge(alloc), order(alloc), geometry(alloc) {
        BindPlan(candidate, alloc);
    }

    void Clear() noexcept {
        groups.Clear();
        rawParentIdx.Clear();
        sourceKeys.Clear();
        keyMerge.Clear();
        leaves.Clear();
        instances.Clear();
        vertices.Clear();
        indices.Clear();
        bounds.Clear();
        children.Clear();
        childMerge.Clear();
        order.Clear();
        candidate.Clear();
    }

    Array<InternalGroupNode> groups;
    Array<uint32_t> rawParentIdx;
    Array<SourceOrderKey> sourceKeys;
    Array<SourceOrderKey> keyMerge;
    Array<InternalLeaf> leaves;
    Array<render::Instance2D> instances;
    Array<render::Vertex2D> vertices;
    Array<uint32_t> indices;
    Array<Rect2> bounds;
    Array<ChildEntry> children;
    Array<ChildEntry> childMerge;
    Array<uint32_t> order;
    SpriteGeometryScratch geometry;
    SpriteGeometryOutput geometryOutput{};
    SpriteFramePlan candidate{};
};
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

SpriteExtractionScratch::SpriteExtractionScratch() noexcept = default;
SpriteExtractionScratch::~SpriteExtractionScratch() = default;
SpriteExtractionScratch::SpriteExtractionScratch(SpriteExtractionScratch&&) noexcept = default;
SpriteExtractionScratch& SpriteExtractionScratch::operator=(SpriteExtractionScratch&&) noexcept = default;
void SpriteExtractionScratch::Reset() noexcept {
    m_storage.Reset();
}


static SpriteBatchSubmitResult ExtractViewportImpl(
    const SpriteBindingCache& bindings, const ViewportExtractionDesc& viewport,
    Span<const SortingGroupDesc> sortingGroups, Span<const SpriteDrawRequest> singleRequests,
    Span<const SpriteInstancedBatchRequest> instancedBatches, AllocatorContext allocator,
    SpriteFramePlan& outPlan, SpriteExtractionStorage* local, Unique<SpriteExtractionStorage>* persistent) noexcept {
    if (!allocator.IsValid()) {
        return MakeBatchFailure(ErrorCode::InvalidArgument, "invalid allocator");
    }
    if (viewport.maxTextureSlots == 0u || viewport.maxTextureSlots > render::kMaxTextureSlotsPerBatch) {
        return MakeBatchFailure(ErrorCode::InvalidArgument, "maxTextureSlots must be in [1..8]");
    }
    if (viewport.enableCulling && !viewport.viewBounds.IsFinite()) {
        return MakeBatchFailure(ErrorCode::InvalidArgument, "viewport viewBounds must be finite");
    }
    const Result<Vec2> rootAxisRes = ValidateAndNormalizeAxis(viewport.rootSortMode, viewport.rootSortAxis, 0u);
    if (rootAxisRes.IsErr()) {
        return MakeBatchFailure(rootAxisRes.GetError().code, "invalid root sort axis");
    }

    const bool reuse = persistent != nullptr;
    if (reuse && (!*persistent || !SameAllocator((*persistent)->groups.GetAllocator(), allocator))) {
        auto next = MakeUnique<SpriteExtractionStorage>(allocator, allocator);
        if (!next) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "sprite extraction scratch allocation failed");
        }
        *persistent = std::move(next);
    }
    SpriteExtractionStorage& work = reuse ? **persistent : *local;
    work.Clear();

    // -------------------------------------------------------------------------
    // Phase 1: Validate SortingGroup tree, detect cycles, resolve disabled promotion & sortAtRoot
    // -------------------------------------------------------------------------
    const size_t groupCount = 1u + sortingGroups.Size();
    auto& groups = work.groups;
    auto& rawParentIdx = work.rawParentIdx;
    if (!groups.Reserve(groupCount) || !rawParentIdx.Reserve(groupCount)) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "group table allocation failed");
    }

    // Group 0 = canvas virtual root.
    InternalGroupNode rootNode{};
    rootNode.groupId = 0u;
    rootNode.effectiveParentIdx = 0u;
    rootNode.enabled = true;
    rootNode.sortMode = viewport.rootSortMode;
    rootNode.unitAxis = rootAxisRes.Value();
    (void)groups.TryPushBack(rootNode);
    (void)rawParentIdx.TryPushBack(0u);

    auto& allSourceKeys = work.sourceKeys;
    if (!allSourceKeys.Reserve(sortingGroups.Size() + singleRequests.Size() + instancedBatches.Size())) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "source key tracking alloc failed");
    }

    for (size_t i = 0u; i < sortingGroups.Size(); ++i) {
        const SortingGroupDesc& g = sortingGroups[i];
        if (g.groupId == 0u) {
            return MakeBatchFailure(ErrorCode::InvalidArgument, "SortingGroup groupId 0 is reserved for virtual root",
                                    static_cast<uint32_t>(i));
        }
        for (size_t prev = 1u; prev < groups.Size(); ++prev) {
            if (groups[prev].groupId == g.groupId) {
                return MakeBatchFailure(ErrorCode::DuplicateKey, "duplicate SortingGroup groupId",
                                        static_cast<uint32_t>(i));
            }
        }
        const Result<Vec2> axisRes = ValidateAndNormalizeAxis(g.sortMode, g.sortAxis, static_cast<uint32_t>(i));
        if (axisRes.IsErr()) {
            return MakeBatchFailure(axisRes.GetError().code, "invalid SortingGroup sort axis",
                                    static_cast<uint32_t>(i));
        }
        if (!g.worldAnchor.IsFinite() || !IsFiniteFloat(g.zDepth)) {
            return MakeBatchFailure(ErrorCode::InvalidArgument, "SortingGroup anchor/zDepth must be finite",
                                    static_cast<uint32_t>(i));
        }

        InternalGroupNode node{};
        node.groupId = g.groupId;
        node.enabled = g.enabled;
        node.sortAtRoot = g.sortAtRoot;
        node.layerRank = g.layerRank;
        node.orderInLayer = g.orderInLayer;
        node.sortMode = g.sortMode;
        node.unitAxis = axisRes.Value();
        node.worldAnchor = g.worldAnchor;
        node.zDepth = g.zDepth;
        node.sourceOrder = g.sourceOrder;
        node.effectiveClipStateId = g.explicitClipStateId;
        (void)groups.TryPushBack(node);
        (void)rawParentIdx.TryPushBack(0u);

        if (g.enabled) {
            (void)allSourceKeys.TryPushBack(g.sourceOrder);
        }
    }

    // Resolve raw parent indices & detect missing parents.
    for (size_t i = 0u; i < sortingGroups.Size(); ++i) {
        const uint32_t pid = sortingGroups[i].parentGroupId;
        if (pid == 0u) {
            rawParentIdx[1u + i] = 0u;
            continue;
        }
        uint32_t found = 0u;
        for (size_t g = 1u; g < groups.Size(); ++g) {
            if (groups[g].groupId == pid) {
                found = static_cast<uint32_t>(g);
                break;
            }
        }
        if (found == 0u) {
            return MakeBatchFailure(ErrorCode::NotFound, "SortingGroup references missing parentGroupId",
                                    static_cast<uint32_t>(i));
        }
        rawParentIdx[1u + i] = found;
    }

    // Cycle detection + max depth + explicit ancestor clip inheritance + disabled promotion + sortAtRoot hoisting.
    for (size_t idx = 1u; idx < groups.Size(); ++idx) {
        uint32_t cur = rawParentIdx[idx];
        uint32_t steps = 0u;
        uint32_t inheritedClip = groups[idx].effectiveClipStateId;
        uint32_t nearestActiveAncestor = 0u;
        bool foundActive = false;

        while (cur != 0u) {
            if (cur == idx || steps >= groupCount) {
                return MakeBatchFailure(ErrorCode::CyclicDependency, "cycle detected in SortingGroup parent chain",
                                        static_cast<uint32_t>(idx - 1u));
            }
            if (steps >= kMaxSortingGroupDepth) {
                return MakeBatchFailure(ErrorCode::OutOfCapacity, "SortingGroup nesting exceeds max depth",
                                        static_cast<uint32_t>(idx - 1u));
            }
            if (inheritedClip == 0u && groups[cur].effectiveClipStateId != 0u) {
                inheritedClip = groups[cur].effectiveClipStateId;
            }
            if (!foundActive && groups[cur].enabled) {
                nearestActiveAncestor = cur;
                foundActive = true;
            }
            cur = rawParentIdx[cur];
            ++steps;
        }

        groups[idx].effectiveClipStateId = inheritedClip;
        if (groups[idx].sortAtRoot) {
            // order-mask.md §1: sortAtRoot moves subtree to canvas root while preserving explicit ancestor clip.
            groups[idx].effectiveParentIdx = 0u;
        } else {
            groups[idx].effectiveParentIdx = foundActive ? nearestActiveAncestor : 0u;
        }
    }

    auto resolveEffectiveGroupIdx = [&](uint32_t requestedGroupId, uint32_t& outGroupIdx,
                                        uint32_t& outInheritedClip) noexcept -> bool {
        if (requestedGroupId == 0u) {
            outGroupIdx = 0u;
            outInheritedClip = 0u;
            return true;
        }
        uint32_t rawIdx = 0u;
        for (size_t g = 1u; g < groups.Size(); ++g) {
            if (groups[g].groupId == requestedGroupId) {
                rawIdx = static_cast<uint32_t>(g);
                break;
            }
        }
        if (rawIdx == 0u) {
            return false;
        }
        outInheritedClip = groups[rawIdx].effectiveClipStateId;
        if (groups[rawIdx].enabled) {
            outGroupIdx = rawIdx;
        } else {
            outGroupIdx = groups[rawIdx].effectiveParentIdx;
        }
        return true;
    };

    // -------------------------------------------------------------------------
    // Phase 2: Validate & extract all single requests and instanced batches into staged buffers
    // -------------------------------------------------------------------------
    auto& leaves = work.leaves;
    auto& stagedInstances = work.instances;
    auto& stagedVertices = work.vertices;
    auto& stagedIndices = work.indices;
    SpriteExtractionStats stats{};

    if (!leaves.Reserve(singleRequests.Size() + instancedBatches.Size())) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "leaf staging alloc failed");
    }

    uint32_t remainingVerts = viewport.maxTotalVertices;
    uint32_t remainingIndices = viewport.maxTotalIndices;

    // 2a. Single sprite requests.
    for (size_t i = 0u; i < singleRequests.Size(); ++i) {
        const SpriteDrawRequest& req = singleRequests[i];
        ++stats.totalRequests;

        if (req.style.paramPageCapacity > 0u && req.style.paramRowIndex >= req.style.paramPageCapacity) {
            return MakeBatchFailure(ErrorCode::OutOfCapacity, "sprite paramRowIndex out of paramPage bounds",
                                    static_cast<uint32_t>(i), req.style.paramRowIndex + 1u);
        }

        uint32_t effGroupIdx = 0u;
        uint32_t inheritedClip = 0u;
        if (!resolveEffectiveGroupIdx(req.style.sortingGroupId, effGroupIdx, inheritedClip)) {
            return MakeBatchFailure(ErrorCode::NotFound, "sprite references unknown sortingGroupId",
                                    static_cast<uint32_t>(i));
        }

        const SpriteResolveOutcome resolved = bindings.ResolveImageRef(req.image, req.hasSlot ? &req.slot : nullptr);
        if (resolved.IsPending()) {
            ++stats.pendingItems;
            continue;
        }
        if (!resolved.IsReady()) {
            return MakeBatchFailure(resolved.error.code, "sprite image ref resolution failed", static_cast<uint32_t>(i));
        }

        SpriteGeometryBudget geomBudget{};
        geomBudget.maxVerticesPerDraw = viewport.maxVerticesPerSegment;
        geomBudget.maxIndicesPerDraw = viewport.maxIndicesPerSegment;
        geomBudget.maxTiledCells = viewport.maxTiledCells;
        geomBudget.remainingFrameVertices = remainingVerts;
        geomBudget.remainingFrameIndices = remainingIndices;

        auto& geomOut = work.geometryOutput;
        const Result<void> geomRes =
            ExtractSpriteGeometryStaged(resolved.source, req.worldTransform, req.style, geomBudget, allocator,
                                        geomOut, work.geometry, reuse);
        if (geomRes.IsErr()) {
            return MakeBatchFailure(geomRes.GetError().code, "sprite geometry extraction failed",
                                    static_cast<uint32_t>(i));
        }

        if (geomOut.skippedEmpty || geomOut.path == SpriteGeometryPath::None) {
            ++stats.emptySkippedItems;
            continue;
        }

        if (viewport.enableCulling && !geomOut.disableFineCull &&
            !BoundsOverlapInclusive(geomOut.worldBounds, viewport.viewBounds)) {
            ++stats.culledItems;
            continue;
        }

        const Vec2 anchor = ComputeRequestAnchor(req, geomOut.worldBounds);
        const InternalGroupNode& parentGroup = groups[effGroupIdx];
        const Result<float> projRes =
            ComputeProjection(parentGroup.sortMode, parentGroup.unitAxis, anchor, req.style.zDepth,
                              static_cast<uint32_t>(i));
        if (projRes.IsErr()) {
            return MakeBatchFailure(projRes.GetError().code, "sprite projection computation failed",
                                    static_cast<uint32_t>(i));
        }

        if (!EnsureRoom(allSourceKeys, 1u)) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "source key tracking alloc failed");
        }
        (void)allSourceKeys.TryPushBack(req.sourceOrder);

        const uint32_t effectiveClip = req.style.clipStateId != 0u ? req.style.clipStateId : inheritedClip;

        if (geomOut.path == SpriteGeometryPath::InstancedQuad48B) {
            if (stagedInstances.Size() + 1u > viewport.maxTotalInstances) {
                return MakeBatchFailure(ErrorCode::OutOfCapacity, "frame instance capacity exceeded",
                                        static_cast<uint32_t>(i), stagedInstances.Size() + 1u);
            }
            if (!EnsureRoom(stagedInstances, 1u) || !EnsureRoom(leaves, 1u)) {
                return MakeBatchFailure(ErrorCode::OutOfMemory, "staged instance alloc failed");
            }
            const uint32_t instOffset = static_cast<uint32_t>(stagedInstances.Size());
            (void)stagedInstances.TryPushBack(geomOut.instance);

            InternalLeaf leaf{};
            leaf.effectiveParentIdx = effGroupIdx;
            leaf.effectiveGroupId = parentGroup.groupId;
            leaf.layerRank = req.style.sortingLayer;
            leaf.orderInLayer = req.style.orderInLayer;
            leaf.projection = projRes.Value();
            leaf.sourceOrder = req.sourceOrder;
            leaf.clipStateId = effectiveClip;
            leaf.stencilStateId = req.style.stencilStateId;
            leaf.orderBarrier = req.style.orderBarrier;
            leaf.pipeline = req.style.pipeline;
            leaf.sampler = req.style.sampler;
            leaf.materialBindingId = req.style.materialBindingId;
            leaf.paramPageId = req.style.paramPageId;
            leaf.blendMode = req.style.blendMode;
            leaf.geometryPath = SpriteGeometryPath::InstancedQuad48B;
            leaf.texture = resolved.source.texture;
            leaf.worldBounds = geomOut.worldBounds;
            leaf.firstInstance = instOffset;
            leaf.instanceCount = 1u;
            (void)leaves.TryPushBack(leaf);
            ++stats.visibleItems;
            ++stats.instancedItemCount;
        } else {
            // IndexedMesh20B: emit one leaf per triangle-boundary chunk (usually 1).
            for (size_t c = 0u; c < geomOut.chunks.Size(); ++c) {
                const SpriteMeshChunk& ch = geomOut.chunks[c];
                if (ch.vertexCount > remainingVerts || ch.indexCount > remainingIndices) {
                    return MakeBatchFailure(ErrorCode::OutOfCapacity, "frame mesh capacity exceeded",
                                            static_cast<uint32_t>(i), stagedVertices.Size() + ch.vertexCount);
                }
                if (!EnsureRoom(stagedVertices, ch.vertexCount) || !EnsureRoom(stagedIndices, ch.indexCount) ||
                    !EnsureRoom(leaves, 1u)) {
                    return MakeBatchFailure(ErrorCode::OutOfMemory, "staged mesh alloc failed");
                }
                const uint32_t vStart = static_cast<uint32_t>(stagedVertices.Size());
                const uint32_t iStart = static_cast<uint32_t>(stagedIndices.Size());
                for (uint32_t v = 0u; v < ch.vertexCount; ++v) {
                    (void)stagedVertices.TryPushBack(geomOut.vertices[ch.firstVertex + v]);
                }
                for (uint32_t k = 0u; k < ch.indexCount; ++k) {
                    (void)stagedIndices.TryPushBack(geomOut.indices[ch.firstIndex + k]);
                }
                remainingVerts -= ch.vertexCount;
                remainingIndices -= ch.indexCount;

                InternalLeaf leaf{};
                leaf.effectiveParentIdx = effGroupIdx;
                leaf.effectiveGroupId = parentGroup.groupId;
                leaf.layerRank = req.style.sortingLayer;
                leaf.orderInLayer = req.style.orderInLayer;
                leaf.projection = projRes.Value();
                leaf.sourceOrder = req.sourceOrder;
                leaf.sourceOrder.partOrder += static_cast<uint32_t>(c);
                leaf.clipStateId = effectiveClip;
                leaf.stencilStateId = req.style.stencilStateId;
                leaf.orderBarrier = req.style.orderBarrier;
                leaf.pipeline = req.style.pipeline;
                leaf.sampler = req.style.sampler;
                leaf.materialBindingId = req.style.materialBindingId;
                leaf.paramPageId = req.style.paramPageId;
                leaf.blendMode = req.style.blendMode;
                leaf.geometryPath = SpriteGeometryPath::IndexedMesh20B;
                leaf.texture = resolved.source.texture;
                leaf.worldBounds = geomOut.worldBounds;
                leaf.firstVertex = vStart;
                leaf.vertexCount = ch.vertexCount;
                leaf.firstIndex = iStart;
                leaf.indexCount = ch.indexCount;
                (void)leaves.TryPushBack(leaf);
            }
            ++stats.visibleItems;
            ++stats.meshItemCount;
        }
    }

    // 2b. Instanced batch requests (sprite.md §1.1 & §5).
    for (size_t b = 0u; b < instancedBatches.Size(); ++b) {
        const SpriteInstancedBatchRequest& batch = instancedBatches[b];
        ++stats.totalRequests;

        if (batch.instances.IsEmpty()) {
            continue; // Zero-item batch succeeds cleanly (sprite.md §1.1).
        }
        if (batch.sharedStyle.drawMode != SpriteDrawMode::Simple) {
            return MakeBatchFailure(ErrorCode::InvalidArgument,
                                    "RenderSpriteInstanced requires Simple drawMode", 0u);
        }
        if (!batch.groupSortAnchor.IsFinite()) {
            return MakeBatchFailure(ErrorCode::InvalidArgument, "instanced batch groupSortAnchor non-finite", 0u);
        }

        uint32_t effGroupIdx = 0u;
        uint32_t inheritedClip = 0u;
        if (!resolveEffectiveGroupIdx(batch.sharedStyle.sortingGroupId, effGroupIdx, inheritedClip)) {
            return MakeBatchFailure(ErrorCode::NotFound, "instanced batch unknown sortingGroupId", 0u);
        }

        const SpriteResolveOutcome resolved =
            bindings.ResolveImageRef(batch.image, batch.hasSlot ? &batch.slot : nullptr);
        if (resolved.IsPending()) {
            ++stats.pendingItems;
            continue;
        }
        if (!resolved.IsReady()) {
            return MakeBatchFailure(resolved.error.code, "instanced batch sprite ref failed", 0u);
        }

        if (!batch.sharedStyle.visible || resolved.source.fullyTransparent) {
            stats.emptySkippedItems += static_cast<uint32_t>(batch.instances.Size());
            continue;
        }

        // Validate ALL instances upfront before reserving or publishing any of them (atomic failure semantics!).
        const uint64_t requiredInstances = static_cast<uint64_t>(stagedInstances.Size()) + batch.instances.Size();
        for (size_t idx = 0u; idx < batch.instances.Size(); ++idx) {
            const SpriteInstanceInput& in = batch.instances[idx];
            if (!IsFiniteTransform(in.worldTransform)) {
                return MakeBatchFailure(ErrorCode::InvalidArgument,
                                        "instanced batch contains non-finite transform", static_cast<uint32_t>(idx),
                                        requiredInstances);
            }
            if (batch.sharedStyle.paramPageCapacity > 0u && in.paramIndex >= batch.sharedStyle.paramPageCapacity) {
                return MakeBatchFailure(ErrorCode::OutOfCapacity, "instanced batch paramIndex out of bounds",
                                        static_cast<uint32_t>(idx), in.paramIndex + 1u);
            }
        }
        if (requiredInstances > viewport.maxTotalInstances) {
            return MakeBatchFailure(ErrorCode::OutOfCapacity, "instanced batch exceeds frame instance capacity",
                                    static_cast<uint32_t>(viewport.maxTotalInstances - stagedInstances.Size()),
                                    requiredInstances);
        }

        const InternalGroupNode& parentGroup = groups[effGroupIdx];
        const Result<float> projRes = ComputeProjection(parentGroup.sortMode, parentGroup.unitAxis,
                                                        batch.groupSortAnchor, batch.sharedStyle.zDepth, 0u);
        if (projRes.IsErr()) {
            return MakeBatchFailure(projRes.GetError().code, "instanced batch projection failed", 0u);
        }

        // Compute per-instance bounds & whole-batch AABB first.
        auto& instBounds = work.bounds;
        instBounds.Clear();
        if (!instBounds.Reserve(batch.instances.Size())) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "instanced bounds alloc failed");
        }
        Rect2 totalBatchBounds{};
        bool hasTotalBounds = false;
        for (size_t idx = 0u; idx < batch.instances.Size(); ++idx) {
            SpriteStyle instStyle = batch.sharedStyle;
            instStyle.flipX = batch.instances[idx].flipX;
            instStyle.flipY = batch.instances[idx].flipY;
            instStyle.colorRgba = batch.instances[idx].colorRgba;
            Rect2 aabb{};
            const Result<void> bRes =
                ComputeSpriteWorldBounds(resolved.source, batch.instances[idx].worldTransform, instStyle, aabb);
            if (bRes.IsErr()) {
                return MakeBatchFailure(bRes.GetError().code, "instanced sprite bounds failed",
                                        static_cast<uint32_t>(idx));
            }
            (void)instBounds.TryPushBack(aabb);
            if (!aabb.IsEmpty()) {
                if (!hasTotalBounds) {
                    totalBatchBounds = aabb;
                    hasTotalBounds = true;
                } else {
                    totalBatchBounds = totalBatchBounds.Merge(aabb);
                }
            }
        }

        if (!hasTotalBounds) {
            stats.emptySkippedItems += static_cast<uint32_t>(batch.instances.Size());
            continue;
        }
        if (viewport.enableCulling && !batch.sharedStyle.unknownDisplacement &&
            !BoundsOverlapInclusive(totalBatchBounds, viewport.viewBounds)) {
            stats.culledItems += static_cast<uint32_t>(batch.instances.Size());
            continue;
        }

        // Contiguous spatial chunking in original order without changing external sorting anchor (sprite.md §5).
        const uint32_t chunkSize = batch.spatialChunkSize > 0u ? batch.spatialChunkSize : 64u;
        const uint32_t startStagedInst = static_cast<uint32_t>(stagedInstances.Size());
        const uint32_t startStagedVert = static_cast<uint32_t>(stagedVertices.Size());
        const uint32_t startStagedIdx = static_cast<uint32_t>(stagedIndices.Size());
        bool batchUsesMesh = resolved.source.rotated90CW;
        if (!batchUsesMesh) {
            for (size_t idx = 0u; idx < batch.instances.Size(); ++idx) {
                const render::DecomposedAffine2D d =
                    render::DecomposeAffine2D(Mat3::FromTransform2D(batch.instances[idx].worldTransform));
                if (d.sheared) {
                    batchUsesMesh = true;
                    break;
                }
            }
        }

        uint32_t emittedInBatch = 0u;
        for (size_t chunkStart = 0u; chunkStart < batch.instances.Size(); chunkStart += chunkSize) {
            const size_t chunkEnd =
                (chunkStart + chunkSize < batch.instances.Size()) ? (chunkStart + chunkSize) : batch.instances.Size();

            if (viewport.enableCulling && !batch.sharedStyle.unknownDisplacement) {
                Rect2 chunkBounds{};
                bool hasChunkBounds = false;
                for (size_t idx = chunkStart; idx < chunkEnd; ++idx) {
                    if (!instBounds[idx].IsEmpty()) {
                        chunkBounds = hasChunkBounds ? chunkBounds.Merge(instBounds[idx]) : instBounds[idx];
                        hasChunkBounds = true;
                    }
                }
                if (!hasChunkBounds || !BoundsOverlapInclusive(chunkBounds, viewport.viewBounds)) {
                    stats.culledItems += static_cast<uint32_t>(chunkEnd - chunkStart);
                    continue;
                }
            }

            for (size_t idx = chunkStart; idx < chunkEnd; ++idx) {
                if (viewport.enableCulling && !batch.sharedStyle.unknownDisplacement &&
                    !BoundsOverlapInclusive(instBounds[idx], viewport.viewBounds)) {
                    ++stats.culledItems;
                    continue;
                }

                SpriteStyle instStyle = batch.sharedStyle;
                instStyle.flipX = batch.instances[idx].flipX;
                instStyle.flipY = batch.instances[idx].flipY;
                instStyle.colorRgba = batch.instances[idx].colorRgba;
                instStyle.paramRowIndex = batch.instances[idx].paramIndex;

                SpriteGeometryBudget geomBudget{};
                geomBudget.maxVerticesPerDraw = viewport.maxVerticesPerSegment;
                geomBudget.maxIndicesPerDraw = viewport.maxIndicesPerSegment;
                geomBudget.remainingFrameVertices = remainingVerts;
                geomBudget.remainingFrameIndices = remainingIndices;

                auto& geomOut = work.geometryOutput;
                const Result<void> geomRes =
                    ExtractSpriteGeometryStaged(resolved.source, batch.instances[idx].worldTransform, instStyle,
                                                geomBudget, allocator, geomOut, work.geometry, reuse);
                if (geomRes.IsErr()) {
                    return MakeBatchFailure(geomRes.GetError().code, "instanced batch element extraction failed",
                                            static_cast<uint32_t>(idx));
                }
                if (geomOut.skippedEmpty) {
                    ++stats.emptySkippedItems;
                    continue;
                }

                if (!batchUsesMesh) {
                    if (!EnsureRoom(stagedInstances, 1u)) {
                        return MakeBatchFailure(ErrorCode::OutOfMemory, "staged instance alloc failed");
                    }
                    (void)stagedInstances.TryPushBack(geomOut.instance);
                    ++emittedInBatch;
                } else {
                    const uint32_t localVertBase = static_cast<uint32_t>(stagedVertices.Size()) - startStagedVert;
                    if (geomOut.path == SpriteGeometryPath::IndexedMesh20B) {
                        if (geomOut.vertices.Size() > remainingVerts || geomOut.indices.Size() > remainingIndices) {
                            return MakeBatchFailure(ErrorCode::OutOfCapacity, "instanced mesh capacity exceeded",
                                                    static_cast<uint32_t>(idx));
                        }
                        if (!EnsureRoom(stagedVertices, geomOut.vertices.Size()) ||
                            !EnsureRoom(stagedIndices, geomOut.indices.Size())) {
                            return MakeBatchFailure(ErrorCode::OutOfMemory, "staged mesh alloc failed");
                        }
                        for (size_t v = 0u; v < geomOut.vertices.Size(); ++v) {
                            (void)stagedVertices.TryPushBack(geomOut.vertices[v]);
                        }
                        for (size_t k = 0u; k < geomOut.indices.Size(); ++k) {
                            (void)stagedIndices.TryPushBack(localVertBase + geomOut.indices[k]);
                        }
                        remainingVerts -= static_cast<uint32_t>(geomOut.vertices.Size());
                        remainingIndices -= static_cast<uint32_t>(geomOut.indices.Size());
                        ++emittedInBatch;
                    } else if (geomOut.path == SpriteGeometryPath::InstancedQuad48B) {
                        // Promote orthogonal instance in a sheared batch to 4 Vertex2D + 6 indices.
                        if (4u > remainingVerts || 6u > remainingIndices) {
                            return MakeBatchFailure(ErrorCode::OutOfCapacity, "instanced mesh capacity exceeded",
                                                    static_cast<uint32_t>(idx));
                        }
                        if (!EnsureRoom(stagedVertices, 4u) || !EnsureRoom(stagedIndices, 6u)) {
                            return MakeBatchFailure(ErrorCode::OutOfMemory, "staged mesh alloc failed");
                        }
                        const Vec2 targetSz =
                            instStyle.useExplicitSize
                                ? instStyle.explicitSize
                                : Vec2(static_cast<float>(resolved.source.sourceWidth) / resolved.source.pixelsPerUnit,
                                       static_cast<float>(resolved.source.sourceHeight) / resolved.source.pixelsPerUnit);
                        const Vec2 piv =
                            instStyle.usePivotOverride ? instStyle.pivotOverride : resolved.source.defaultPivot;
                        const Vec2 q[4] = {
                            Vec2(static_cast<float>(resolved.source.cropX), static_cast<float>(resolved.source.cropY)),
                            Vec2(static_cast<float>(resolved.source.cropX + resolved.source.cropW),
                                 static_cast<float>(resolved.source.cropY)),
                            Vec2(static_cast<float>(resolved.source.cropX + resolved.source.cropW),
                                 static_cast<float>(resolved.source.cropY + resolved.source.cropH)),
                            Vec2(static_cast<float>(resolved.source.cropX),
                                 static_cast<float>(resolved.source.cropY + resolved.source.cropH)),
                        };
                        const uint32_t finalColor =
                            MultiplyRgbaOpacity(instStyle.colorRgba, instStyle.parentOpacity);
                        for (uint32_t c = 0u; c < 4u; ++c) {
                            const MappedSourceVertex mv = EvaluateSourcePoint(
                                resolved.source, targetSz, piv, instStyle.flipX, instStyle.flipY, q[c]);
                            const Vec2 wp = batch.instances[idx].worldTransform.Apply(mv.localPos);
                            render::Vertex2D v{};
                            v.x = NormalizeZeroFloat(wp.x);
                            v.y = NormalizeZeroFloat(wp.y);
                            v.colorRGBA = finalColor;
                            v.u = mv.uv.x;
                            v.v = mv.uv.y;
                            (void)stagedVertices.TryPushBack(v);
                        }
                        const float fDet = (instStyle.flipX ? -1.0f : 1.0f) * (instStyle.flipY ? -1.0f : 1.0f);
                        const bool rev = (batch.instances[idx].worldTransform.Determinant() * fDet) < 0.0f;
                        if (rev) {
                            (void)stagedIndices.TryPushBack(localVertBase + 0u);
                            (void)stagedIndices.TryPushBack(localVertBase + 2u);
                            (void)stagedIndices.TryPushBack(localVertBase + 1u);
                            (void)stagedIndices.TryPushBack(localVertBase + 0u);
                            (void)stagedIndices.TryPushBack(localVertBase + 3u);
                            (void)stagedIndices.TryPushBack(localVertBase + 2u);
                        } else {
                            (void)stagedIndices.TryPushBack(localVertBase + 0u);
                            (void)stagedIndices.TryPushBack(localVertBase + 1u);
                            (void)stagedIndices.TryPushBack(localVertBase + 2u);
                            (void)stagedIndices.TryPushBack(localVertBase + 0u);
                            (void)stagedIndices.TryPushBack(localVertBase + 2u);
                            (void)stagedIndices.TryPushBack(localVertBase + 3u);
                        }
                        remainingVerts -= 4u;
                        remainingIndices -= 6u;
                        ++emittedInBatch;
                    }
                }
            }
        }

        if (emittedInBatch == 0u) {
            continue;
        }

        if (!EnsureRoom(allSourceKeys, 1u) || !EnsureRoom(leaves, 1u)) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "batch leaf alloc failed");
        }
        (void)allSourceKeys.TryPushBack(batch.sourceOrder);

        const uint32_t effectiveClip =
            batch.sharedStyle.clipStateId != 0u ? batch.sharedStyle.clipStateId : inheritedClip;

        InternalLeaf leaf{};
        leaf.effectiveParentIdx = effGroupIdx;
        leaf.effectiveGroupId = parentGroup.groupId;
        leaf.layerRank = batch.sharedStyle.sortingLayer;
        leaf.orderInLayer = batch.sharedStyle.orderInLayer;
        leaf.projection = projRes.Value();
        leaf.sourceOrder = batch.sourceOrder;
        leaf.clipStateId = effectiveClip;
        leaf.stencilStateId = batch.sharedStyle.stencilStateId;
        leaf.orderBarrier = batch.sharedStyle.orderBarrier;
        leaf.pipeline = batch.sharedStyle.pipeline;
        leaf.sampler = batch.sharedStyle.sampler;
        leaf.materialBindingId = batch.sharedStyle.materialBindingId;
        leaf.paramPageId = batch.sharedStyle.paramPageId;
        leaf.blendMode = batch.sharedStyle.blendMode;
        leaf.texture = resolved.source.texture;
        leaf.worldBounds = totalBatchBounds;
        if (!batchUsesMesh) {
            leaf.geometryPath = SpriteGeometryPath::InstancedQuad48B;
            leaf.firstInstance = startStagedInst;
            leaf.instanceCount = static_cast<uint32_t>(stagedInstances.Size()) - startStagedInst;
            stats.instancedItemCount += emittedInBatch;
        } else {
            leaf.geometryPath = SpriteGeometryPath::IndexedMesh20B;
            leaf.firstVertex = startStagedVert;
            leaf.vertexCount = static_cast<uint32_t>(stagedVertices.Size()) - startStagedVert;
            leaf.firstIndex = startStagedIdx;
            leaf.indexCount = static_cast<uint32_t>(stagedIndices.Size()) - startStagedIdx;
            stats.meshItemCount += emittedInBatch;
        }
        (void)leaves.TryPushBack(leaf);
        stats.visibleItems += emittedInBatch;
    }

    // Reject duplicate full SourceOrderKeys across all active groups and emitted leaves (order-mask.md §2).
    const Result<void> dupCheck = CheckDuplicateSourceKeys(allSourceKeys, work.keyMerge, reuse);
    if (dupCheck.IsErr()) {
        return MakeBatchFailure(dupCheck.GetError().code, "duplicate SourceOrderKey in viewport domain",
                                dupCheck.GetError().position);
    }

    // -------------------------------------------------------------------------
    // Phase 3: Build CSR child arrays, iterative bottom-up stable merge sort per group, flatten tree
    // -------------------------------------------------------------------------
    uint32_t totalChildren = 0u;
    for (size_t g = 1u; g < groups.Size(); ++g) {
        if (!groups[g].enabled) {
            continue;
        }
        ++groups[groups[g].effectiveParentIdx].childCount;
        ++totalChildren;
    }
    for (size_t l = 0u; l < leaves.Size(); ++l) {
        ++groups[leaves[l].effectiveParentIdx].childCount;
        ++totalChildren;
    }

    uint32_t prefix = 0u;
    for (size_t g = 0u; g < groups.Size(); ++g) {
        groups[g].childFirst = prefix;
        groups[g].childWriteCursor = prefix;
        prefix += groups[g].childCount;
    }

    auto& children = work.children;
    auto& mergeScratch = work.childMerge;
    if (totalChildren > 0u) {
        if (!children.Reserve(totalChildren) || !mergeScratch.Reserve(totalChildren)) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "CSR child buffer alloc failed");
        }
        for (uint32_t i = 0u; i < totalChildren; ++i) {
            (void)children.TryPushBack(ChildEntry{});
            (void)mergeScratch.TryPushBack(ChildEntry{});
        }
    }

    for (size_t g = 1u; g < groups.Size(); ++g) {
        if (!groups[g].enabled) {
            continue;
        }
        const uint32_t pIdx = groups[g].effectiveParentIdx;
        const InternalGroupNode& parent = groups[pIdx];
        const Result<float> projRes = ComputeProjection(parent.sortMode, parent.unitAxis, groups[g].worldAnchor,
                                                        groups[g].zDepth, static_cast<uint32_t>(g));
        if (projRes.IsErr()) {
            return MakeBatchFailure(projRes.GetError().code, "group projection computation failed",
                                    static_cast<uint32_t>(g));
        }
        ChildEntry entry{};
        entry.isGroup = true;
        entry.index = static_cast<uint32_t>(g);
        entry.key = SortTuple{groups[g].layerRank, groups[g].orderInLayer, projRes.Value(), groups[g].sourceOrder};
        children[groups[pIdx].childWriteCursor++] = entry;
    }
    for (size_t l = 0u; l < leaves.Size(); ++l) {
        const uint32_t pIdx = leaves[l].effectiveParentIdx;
        ChildEntry entry{};
        entry.isGroup = false;
        entry.index = static_cast<uint32_t>(l);
        entry.key = SortTuple{leaves[l].layerRank, leaves[l].orderInLayer, leaves[l].projection, leaves[l].sourceOrder};
        children[groups[pIdx].childWriteCursor++] = entry;
    }

    for (size_t g = 0u; g < groups.Size(); ++g) {
        if (groups[g].childCount > 1u) {
            StableMergeSortRange(children.Data() + groups[g].childFirst, mergeScratch.Data(), groups[g].childCount);
        }
    }

    // Iterative DFS flattening from virtual root 0 (explicit bounded stack, order-mask.md §3).
    auto& orderedLeafIndices = work.order;
    if (leaves.Size() > 0u && !orderedLeafIndices.Reserve(leaves.Size())) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "ordered leaf index alloc failed");
    }

    struct StackFrame {
        uint32_t groupIdx = 0u;
        uint32_t cursor = 0u;
    };
    FixedArray<StackFrame, kMaxSortingGroupDepth + 2u> stack{};
    uint32_t stackDepth = 0u;
    stack[stackDepth++] = StackFrame{0u, 0u};

    while (stackDepth > 0u) {
        StackFrame& top = stack[stackDepth - 1u];
        const InternalGroupNode& grp = groups[top.groupIdx];
        if (top.cursor >= grp.childCount) {
            --stackDepth;
            continue;
        }
        const ChildEntry& ch = children[grp.childFirst + top.cursor];
        ++top.cursor;
        if (ch.isGroup) {
            if (stackDepth >= kMaxSortingGroupDepth + 2u) {
                return MakeBatchFailure(ErrorCode::OutOfCapacity, "group traversal stack overflow");
            }
            stack[stackDepth++] = StackFrame{ch.index, 0u};
        } else {
            (void)orderedLeafIndices.TryPushBack(ch.index);
        }
    }

    // -------------------------------------------------------------------------
    // Phase 4: Build contiguous sorted SpriteDrawSegments & pack final buffers atomically
    // -------------------------------------------------------------------------
    auto& candidate = work.candidate;
    candidate.viewport = viewport;

    if (orderedLeafIndices.Size() > 0u) {
        // One leaf opens at most one segment. Avoid retaining two 16-segment
        // allocations for small worlds when both plans are kept between frames.
        if (reuse && candidate.segments.Capacity() == 0u && orderedLeafIndices.Size() < 16u &&
            !candidate.segments.Reserve(orderedLeafIndices.Size())) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "candidate segment alloc failed");
        }
        if (!candidate.orderedRecords.Reserve(orderedLeafIndices.Size())) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "candidate orderedRecords alloc failed");
        }
    }
    if (stagedInstances.Size() > 0u && !candidate.instances.Reserve(stagedInstances.Size())) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "candidate instances alloc failed");
    }
    if (stagedVertices.Size() > 0u && !candidate.meshVertices.Reserve(stagedVertices.Size())) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "candidate vertices alloc failed");
    }

    // Decide 16-bit vs 32-bit index format per segment as we build segments.
    if (stagedIndices.Size() > 0u) {
        if (!candidate.meshIndices16.Reserve(stagedIndices.Size()) ||
            !candidate.meshIndices32.Reserve(stagedIndices.Size())) {
            return MakeBatchFailure(ErrorCode::OutOfMemory, "candidate indices alloc failed");
        }
    }

    uint64_t nextDrawSeq = 1u;
    bool hasOpenSegment = false;
    SpriteDrawSegment currentSeg{};

    auto flushCurrentSegment = [&]() noexcept -> bool {
        if (!hasOpenSegment) {
            return true;
        }
        if (!EnsureRoom(candidate.segments, 1u)) {
            return false;
        }
        const size_t reasonIdx = static_cast<size_t>(currentSeg.breakReason);
        if (reasonIdx < static_cast<size_t>(SpriteBatchBreakReason::Count)) {
            ++stats.breakCounts[reasonIdx];
        }
        (void)candidate.segments.TryPushBack(currentSeg);
        hasOpenSegment = false;
        return true;
    };

    for (size_t ord = 0u; ord < orderedLeafIndices.Size(); ++ord) {
        const InternalLeaf& leaf = leaves[orderedLeafIndices[ord]];
        const uint64_t drawSeq = nextDrawSeq++;
        const bool isInstanced = (leaf.geometryPath == SpriteGeometryPath::InstancedQuad48B);

        SpriteBatchBreakReason breakReason = SpriteBatchBreakReason::None;
        int32_t existingTexSlot = -1;

        if (!hasOpenSegment) {
            breakReason = SpriteBatchBreakReason::FirstSegment;
        } else {
            breakReason = CompareSegmentState(currentSeg, leaf);
            if (breakReason == SpriteBatchBreakReason::None) {
                if (viewport.maxItemsPerSegment > 0u && currentSeg.itemCount + 1u > viewport.maxItemsPerSegment) {
                    breakReason = SpriteBatchBreakReason::ElementLimit;
                } else {
                    const uint32_t effectiveSlotCap = isInstanced ? viewport.maxTextureSlots : 1u;
                    existingTexSlot = FindTextureSlotInSegment(currentSeg, leaf.texture);
                    if (existingTexSlot < 0 && currentSeg.textureSlotCount >= effectiveSlotCap) {
                        breakReason = SpriteBatchBreakReason::TextureSlotsFull;
                    } else if (!isInstanced) {
                        if (currentSeg.vertexCount + leaf.vertexCount > viewport.maxVerticesPerSegment ||
                            currentSeg.elementCount + leaf.indexCount > viewport.maxIndicesPerSegment) {
                            breakReason = SpriteBatchBreakReason::VertexOrIndexLimit;
                        }
                    }
                }
            }
        }

        if (breakReason != SpriteBatchBreakReason::None) {
            if (!flushCurrentSegment()) {
                return MakeBatchFailure(ErrorCode::OutOfMemory, "segment table alloc failed");
            }
            currentSeg = SpriteDrawSegment{};
            currentSeg.viewportId = viewport.viewportId;
            currentSeg.targetId = viewport.targetId;
            currentSeg.canvasId = viewport.canvasId;
            currentSeg.canvasOrder = viewport.canvasOrder;
            currentSeg.canvasCreateOrder = viewport.canvasCreateOrder;
            currentSeg.groupId = leaf.effectiveGroupId;
            currentSeg.clipStateId = leaf.clipStateId;
            currentSeg.stencilStateId = leaf.stencilStateId;
            currentSeg.orderBarrier = leaf.orderBarrier;
            currentSeg.pipeline = leaf.pipeline;
            currentSeg.sampler = leaf.sampler;
            currentSeg.materialBindingId = leaf.materialBindingId;
            currentSeg.paramPageId = leaf.paramPageId;
            currentSeg.blendMode = leaf.blendMode;
            currentSeg.sortingLayer = leaf.layerRank;
            currentSeg.orderInLayer = leaf.orderInLayer;
            currentSeg.kind = isInstanced ? render::Draw2DKind::InstancedQuad48B : render::Draw2DKind::IndexedMesh20B;
            currentSeg.firstElement = isInstanced ? static_cast<uint32_t>(candidate.instances.Size())
                                                  : static_cast<uint32_t>(candidate.meshIndices16.Size());
            currentSeg.firstVertex = static_cast<uint32_t>(candidate.meshVertices.Size());
            currentSeg.indexFormat = (viewport.maxVerticesPerSegment <= 65535u) ? rhi::IndexFormat::Uint16
                                                                                : rhi::IndexFormat::Uint32;
            if (!isInstanced && currentSeg.indexFormat == rhi::IndexFormat::Uint32) {
                currentSeg.firstElement = static_cast<uint32_t>(candidate.meshIndices32.Size());
            }
            currentSeg.firstDrawSeq = drawSeq;
            currentSeg.lastDrawSeq = drawSeq;
            currentSeg.breakReason = breakReason;
            hasOpenSegment = true;
            existingTexSlot = -1;
        }

        uint32_t texSlot = 0u;
        if (existingTexSlot >= 0) {
            texSlot = static_cast<uint32_t>(existingTexSlot);
        } else {
            texSlot = currentSeg.textureSlotCount;
            currentSeg.textureSlots[currentSeg.textureSlotCount++] = leaf.texture;
        }

        if (isInstanced) {
            for (uint32_t k = 0u; k < leaf.instanceCount; ++k) {
                render::Instance2D inst = stagedInstances[leaf.firstInstance + k];
                // Replace low 4 bits [0..3] with assigned segment texture slot.
                inst.packedFlags = (inst.packedFlags & ~0x0Fu) | (texSlot & 0x0Fu);
                (void)candidate.instances.TryPushBack(inst);
            }
            currentSeg.elementCount += leaf.instanceCount;
        } else {
            const uint32_t baseVertInSeg = currentSeg.vertexCount;
            for (uint32_t v = 0u; v < leaf.vertexCount; ++v) {
                (void)candidate.meshVertices.TryPushBack(stagedVertices[leaf.firstVertex + v]);
            }
            for (uint32_t k = 0u; k < leaf.indexCount; ++k) {
                const uint32_t relIdx = baseVertInSeg + stagedIndices[leaf.firstIndex + k];
                if (currentSeg.indexFormat == rhi::IndexFormat::Uint16) {
                    (void)candidate.meshIndices16.TryPushBack(static_cast<uint16_t>(relIdx));
                } else {
                    (void)candidate.meshIndices32.TryPushBack(relIdx);
                }
            }
            currentSeg.vertexCount += leaf.vertexCount;
            currentSeg.elementCount += leaf.indexCount;
        }

        ++currentSeg.itemCount;
        currentSeg.lastDrawSeq = drawSeq;

        SpriteOrderedDrawRecord rec{};
        rec.drawSeq = drawSeq;
        rec.sourceOrder = leaf.sourceOrder;
        rec.groupId = leaf.effectiveGroupId;
        rec.layerRank = leaf.layerRank;
        rec.orderInLayer = leaf.orderInLayer;
        rec.projection = leaf.projection;
        rec.geometryPath = leaf.geometryPath;
        rec.texture = leaf.texture;
        rec.segmentIndex = static_cast<uint32_t>(candidate.segments.Size());
        rec.clipStateId = leaf.clipStateId;
        rec.worldBounds = leaf.worldBounds;
        (void)candidate.orderedRecords.TryPushBack(rec);
    }

    if (!flushCurrentSegment()) {
        return MakeBatchFailure(ErrorCode::OutOfMemory, "final segment flush failed");
    }

    stats.segmentCount = static_cast<uint32_t>(candidate.segments.Size());
    stats.totalInstances = static_cast<uint32_t>(candidate.instances.Size());
    stats.totalVertices = static_cast<uint32_t>(candidate.meshVertices.Size());
    stats.totalIndices =
        static_cast<uint32_t>(candidate.meshIndices16.Size()) + static_cast<uint32_t>(candidate.meshIndices32.Size());
    stats.totalUploadBytes = static_cast<uint64_t>(stats.totalInstances) * sizeof(render::Instance2D) +
                             static_cast<uint64_t>(stats.totalVertices) * sizeof(render::Vertex2D) +
                             static_cast<uint64_t>(candidate.meshIndices16.Size()) * sizeof(uint16_t) +
                             static_cast<uint64_t>(candidate.meshIndices32.Size()) * sizeof(uint32_t);
    candidate.stats = stats;

    // Atomic publish: swap candidate into outPlan only after full validation & construction succeed.
    // Only recycle storage belonging to the same allocator. An externally
    // supplied plan may have been created by another world or test domain.
    if (reuse && CanRecycle(outPlan, allocator)) {
        SpriteFramePlan old = std::move(outPlan);
        outPlan = std::move(candidate);
        candidate = std::move(old);
    } else {
        outPlan = std::move(candidate);
        if (reuse) {
            BindPlan(candidate, allocator);
        }
    }

    SpriteBatchSubmitResult ok{};
    ok.acceptedCount = stats.visibleItems;
    return ok;
}

SpriteBatchSubmitResult SpriteExtractor::ExtractViewport(
    const SpriteBindingCache& bindings, const ViewportExtractionDesc& viewport,
    Span<const SortingGroupDesc> sortingGroups, Span<const SpriteDrawRequest> singleRequests,
    Span<const SpriteInstancedBatchRequest> instancedBatches, AllocatorContext allocator,
    SpriteFramePlan& outPlan) noexcept {
    SpriteExtractionStorage local(allocator);
    return ExtractViewportImpl(bindings, viewport, sortingGroups, singleRequests, instancedBatches, allocator,
                               outPlan, &local, nullptr);
}

SpriteBatchSubmitResult SpriteExtractionScratch::ExtractViewport(
    const SpriteBindingCache& bindings, const ViewportExtractionDesc& viewport,
    Span<const SortingGroupDesc> sortingGroups, Span<const SpriteDrawRequest> singleRequests,
    Span<const SpriteInstancedBatchRequest> instancedBatches, AllocatorContext allocator,
    SpriteFramePlan& outPlan) noexcept {
    return ExtractViewportImpl(bindings, viewport, sortingGroups, singleRequests, instancedBatches, allocator,
                               outPlan, nullptr, &m_storage);
}

Result<void> SpriteExtractor::SubmitPlanToGraphics2D(const SpriteFramePlan& plan,
                                                     render::Graphics2D& graphics) noexcept {
    if (!graphics.IsInitialized()) {
        return Result<void>::Failure(MakeExtractError(ErrorCode::InvalidState, "Graphics2D not initialized", 0u));
    }

    // Pre-validate all segment slices and compute exact P11 MultiSegmentBudget2D BEFORE writing anything.
    render::MultiSegmentBudget2D budget{};
    for (size_t s = 0u; s < plan.segments.Size(); ++s) {
        const SpriteDrawSegment& seg = plan.segments[s];
        if (seg.elementCount == 0u) {
            continue;
        }
        if (seg.kind == render::Draw2DKind::InstancedQuad48B) {
            if (seg.firstElement > plan.instances.Size() ||
                seg.elementCount > plan.instances.Size() - seg.firstElement) {
                return Result<void>::Failure(
                    MakeExtractError(ErrorCode::InvalidState, "segment instance slice out of bounds",
                                     static_cast<uint32_t>(s)));
            }
            budget.itemCount += seg.elementCount;
            budget.instanceCount += seg.elementCount;
        } else {
            if (seg.firstVertex > plan.meshVertices.Size() ||
                seg.vertexCount > plan.meshVertices.Size() - seg.firstVertex) {
                return Result<void>::Failure(
                    MakeExtractError(ErrorCode::InvalidState, "segment vertex slice out of bounds",
                                     static_cast<uint32_t>(s)));
            }
            if (seg.indexFormat == rhi::IndexFormat::Uint16) {
                if (seg.firstElement > plan.meshIndices16.Size() ||
                    seg.elementCount > plan.meshIndices16.Size() - seg.firstElement) {
                    return Result<void>::Failure(
                        MakeExtractError(ErrorCode::InvalidState, "segment u16 index slice out of bounds",
                                         static_cast<uint32_t>(s)));
                }
                budget.index16Count += seg.elementCount;
            } else {
                if (seg.firstElement > plan.meshIndices32.Size() ||
                    seg.elementCount > plan.meshIndices32.Size() - seg.firstElement) {
                    return Result<void>::Failure(
                        MakeExtractError(ErrorCode::InvalidState, "segment u32 index slice out of bounds",
                                         static_cast<uint32_t>(s)));
                }
                budget.index32Count += seg.elementCount;
            }
            budget.itemCount += 1u;
            budget.meshPayloadCount += 1u;
            budget.vertexCount += seg.vertexCount;
        }
    }

    if (budget.itemCount == 0u) {
        return Result<void>::Success();
    }

    // Acquire P11 atomic multi-segment reservation: any failure rolls back completely (zero partial submission).
    Result<render::MultiSegmentReservation2D> resvRes = graphics.ReserveMultiSegment(budget);
    if (resvRes.IsErr()) {
        return Result<void>::Failure(resvRes.GetError());
    }
    render::MultiSegmentReservation2D reservation = resvRes.Value();

    graphics.SetActiveCanvas(plan.viewport.canvasId, plan.viewport.canvasOrder, plan.viewport.canvasCreateOrder,
                             plan.viewport.viewportId);

    for (size_t s = 0u; s < plan.segments.Size(); ++s) {
        const SpriteDrawSegment& seg = plan.segments[s];
        if (seg.elementCount == 0u) {
            continue;
        }
        const rhi::TextureHandle primaryTex = seg.textureSlotCount > 0u ? seg.textureSlots[0] : rhi::TextureHandle{};

        if (seg.kind == render::Draw2DKind::InstancedQuad48B) {
            render::DrawSubmitOptions opts{};
            opts.pipeline = seg.pipeline;
            opts.sampler = seg.sampler;
            opts.materialBindingId = seg.materialBindingId;
            opts.blendMode = seg.blendMode;
            opts.sortingLayer = seg.sortingLayer;
            opts.zIndex = seg.orderInLayer;
            opts.groupOrder = seg.groupId;
            opts.groupMode = render::DrawGroupMode::NormalPainterOrder;
            opts.explicitStableOrder = seg.firstDrawSeq;
            opts.isOpaque = (seg.blendMode == static_cast<uint8_t>(render::BlendMode2D::Opaque));

            // Submit contiguous runs per texture slot so Graphics2D receives exact per-instance textures
            // even when the segment packed multiple textures (K > 1).
            uint32_t offset = 0u;
            while (offset < seg.elementCount) {
                const uint32_t slot = plan.instances[seg.firstElement + offset].packedFlags & 0x0Fu;
                uint32_t runLen = 1u;
                while (offset + runLen < seg.elementCount &&
                       (plan.instances[seg.firstElement + offset + runLen].packedFlags & 0x0Fu) == slot) {
                    ++runLen;
                }
                const rhi::TextureHandle runTex =
                    slot < seg.textureSlotCount ? seg.textureSlots[slot] : primaryTex;
                opts.explicitStableOrder = seg.firstDrawSeq + offset;
                const Span<const render::Instance2D> slice(plan.instances.Data() + seg.firstElement + offset, runLen);
                const Result<void> step = graphics.DrawInstances(runTex, slice, opts);
                if (step.IsErr()) {
                    graphics.RollbackMultiSegment(reservation);
                    return step;
                }
                offset += runLen;
            }
        } else {
            render::Mesh2DData mesh{};
            mesh.vertices = Span<const render::Vertex2D>(plan.meshVertices.Data() + seg.firstVertex, seg.vertexCount);
            mesh.indexFormat = seg.indexFormat;
            if (seg.indexFormat == rhi::IndexFormat::Uint16) {
                mesh.indices16 = Span<const uint16_t>(plan.meshIndices16.Data() + seg.firstElement, seg.elementCount);
            } else {
                mesh.indices32 = Span<const uint32_t>(plan.meshIndices32.Data() + seg.firstElement, seg.elementCount);
            }
            mesh.texture = primaryTex;
            mesh.sampler = seg.sampler;
            mesh.pipeline = seg.pipeline;
            mesh.materialBindingId = seg.materialBindingId;
            mesh.blendMode = seg.blendMode;
            mesh.isOpaque = (seg.blendMode == static_cast<uint8_t>(render::BlendMode2D::Opaque));

            const Result<void> step = graphics.DrawMesh(mesh, seg.sortingLayer, seg.orderInLayer, seg.groupId,
                                                        render::DrawGroupMode::NormalPainterOrder, seg.firstDrawSeq, 0u);
            if (step.IsErr()) {
                graphics.RollbackMultiSegment(reservation);
                return step;
            }
        }
    }

    graphics.CommitMultiSegment(reservation);
    return Result<void>::Success();
}

} // namespace nova::presentation::sprites
