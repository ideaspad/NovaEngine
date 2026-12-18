#include "world_sync.hpp"
#include <string.h>

namespace nova::scene {
namespace {

uint32_t ComputeSyncBucketCount(uint32_t capacity) noexcept {
    uint32_t buckets = 8u;
    const uint32_t target = capacity * 2u;
    while (buckets < target) {
        buckets <<= 1u;
    }
    return buckets;
}

bool TransformBitDifferent(const Transform2D& a, const Transform2D& b) noexcept {
    return memcmp(&a, &b, sizeof(Transform2D)) != 0;
}

struct FlagGuard {
    explicit FlagGuard(bool& flag) noexcept : active(flag) {
        active = true;
    }
    ~FlagGuard() noexcept {
        active = false;
    }
    bool& active;
};

} // namespace

SyncPlanner::SyncPlanner(AllocatorContext allocator) noexcept
    : m_alloc(allocator), m_uuidBuckets(allocator), m_parentSpecIdx(allocator), m_hasChild(allocator),
      m_visitState(allocator), m_depth(allocator), m_depthCounts(allocator), m_topoOrder(allocator),
      m_dfsStack(allocator), m_worldMatrices(allocator), m_existingHandles(allocator), m_retainedSlots(allocator),
      m_removedHandles(allocator), m_destroyedUuids(allocator) {}

void SyncPlanner::ResetBuffers() noexcept {
    m_uuidBuckets.Reset();
    m_parentSpecIdx.Reset();
    m_hasChild.Reset();
    m_visitState.Reset();
    m_depth.Reset();
    m_depthCounts.Reset();
    m_topoOrder.Reset();
    m_dfsStack.Reset();
    m_worldMatrices.Reset();
    m_existingHandles.Reset();
    m_retainedSlots.Reset();
    m_removedHandles.Reset();
    m_destroyedUuids.Reset();
    m_capacity = 0;
    m_bucketCount = 0;
}

Result<void> SyncPlanner::Reserve(uint32_t maxCapacity) {
    if (m_dispatchingDestroy) {
        return Fail(ErrorCode::InvalidState, "destroy notifications");
    }
    if (!maxCapacity || maxCapacity > kWorldEntityCapacityLimit || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "sync planner capacity");
    }
    if (maxCapacity <= m_capacity) {
        return {};
    }
    const uint32_t buckets = ComputeSyncBucketCount(maxCapacity);
    Array<uint32_t> uuidBuckets(m_alloc);
    Array<uint32_t> parentSpecIdx(m_alloc);
    Array<uint8_t> hasChild(m_alloc);
    Array<uint8_t> visitState(m_alloc);
    Array<uint32_t> depth(m_alloc);
    Array<uint32_t> depthCounts(m_alloc);
    Array<uint32_t> topoOrder(m_alloc);
    Array<uint32_t> dfsStack(m_alloc);
    Array<Transform2D> worldMatrices(m_alloc);
    Array<EntityHandle> existingHandles(m_alloc);
    Array<uint8_t> retainedSlots(m_alloc);
    Array<EntityHandle> removedHandles(m_alloc);
    Array<EntityUUID> destroyedUuids(m_alloc);

    if (!PrepareColumn(uuidBuckets, buckets, kInvalidIndex) ||
        !PrepareColumn(parentSpecIdx, maxCapacity, kInvalidIndex) ||
        !PrepareColumn(hasChild, maxCapacity, uint8_t{0u}) ||
        !PrepareColumn(visitState, maxCapacity, uint8_t{0u}) ||
        !PrepareColumn(depth, maxCapacity, uint32_t{0u}) ||
        !PrepareColumn(depthCounts, maxCapacity + 1u, uint32_t{0u}) ||
        !PrepareColumn(topoOrder, maxCapacity, uint32_t{0u}) ||
        !PrepareColumn(dfsStack, maxCapacity, uint32_t{0u}) ||
        !PrepareColumn(worldMatrices, maxCapacity, Transform2D{}) ||
        !PrepareColumn(existingHandles, maxCapacity, EntityHandle{}) ||
        !PrepareColumn(retainedSlots, maxCapacity, uint8_t{0u}) ||
        !removedHandles.Reserve(maxCapacity) ||
        !destroyedUuids.Reserve(maxCapacity)) {
        return Fail(ErrorCode::OutOfMemory, "sync planner");
    }

    m_uuidBuckets = std::move(uuidBuckets);
    m_parentSpecIdx = std::move(parentSpecIdx);
    m_hasChild = std::move(hasChild);
    m_visitState = std::move(visitState);
    m_depth = std::move(depth);
    m_depthCounts = std::move(depthCounts);
    m_topoOrder = std::move(topoOrder);
    m_dfsStack = std::move(dfsStack);
    m_worldMatrices = std::move(worldMatrices);
    m_existingHandles = std::move(existingHandles);
    m_retainedSlots = std::move(retainedSlots);
    m_removedHandles = std::move(removedHandles);
    m_destroyedUuids = std::move(destroyedUuids);
    m_capacity = maxCapacity;
    m_bucketCount = buckets;
    return {};
}

Result<void> SyncPlanner::EnsureReserved(uint32_t worldCapacity) {
    if (!worldCapacity || worldCapacity > kWorldEntityCapacityLimit) {
        return Fail(ErrorCode::InvalidArgument, "world capacity");
    }
    if (m_capacity < worldCapacity) {
        return Reserve(worldCapacity);
    }
    return {};
}

uint32_t SyncPlanner::LookupDesired(Span<const EntitySpec> desired, EntityUUID id) const noexcept {
    if (!id.Valid() || m_bucketCount == 0u) {
        return kInvalidIndex;
    }
    const uint32_t mask = m_bucketCount - 1u;
    uint32_t bucket = static_cast<uint32_t>(HashKey(id)) & mask;
    for (;;) {
        const uint32_t idx = m_uuidBuckets.Data()[bucket];
        if (idx == kInvalidIndex) {
            return kInvalidIndex;
        }
        if (desired[idx].id == id) {
            return idx;
        }
        bucket = (bucket + 1u) & mask;
    }
}

Result<SyncStats> SyncPlanner::RunCandidateValidation(Span<const EntitySpec> desired, uint32_t worldCapacity,
                                                      SyncOptions options) {
    if (!worldCapacity || worldCapacity > kWorldEntityCapacityLimit) {
        return Fail(ErrorCode::InvalidArgument, "world capacity");
    }
    if (desired.Size() > worldCapacity) {
        return Fail(ErrorCode::OutOfCapacity, "entity count", worldCapacity);
    }
    Result<void> reserved = EnsureReserved(worldCapacity);
    if (!reserved) {
        return reserved.GetError();
    }

    SyncStats stats{};
    const uint32_t count = static_cast<uint32_t>(desired.Size());
    stats.desiredCount = count;
    if (count == 0u) {
        return stats;
    }

    // Clear only the bucket table and active prefix [0..count) for O(N) work with zero heap allocations.
    for (uint32_t b = 0; b < m_bucketCount; ++b) {
        m_uuidBuckets.Data()[b] = kInvalidIndex;
    }
    const uint32_t mask = m_bucketCount - 1u;

    // Pass 1: Validate non-zero 128-bit UUIDs, local transform finiteness, and O(1) open-addressed uniqueness.
    for (uint32_t i = 0; i < count; ++i) {
        const EntitySpec& spec = desired[i];
        if (!spec.id.Valid()) {
            return Fail(ErrorCode::InvalidArgument, "uuid", i);
        }
        if (!Hierarchy::Finite(spec.local)) {
            return Fail(ErrorCode::InvalidArgument, "local transform", i);
        }
        uint32_t bucket = static_cast<uint32_t>(HashKey(spec.id)) & mask;
        while (m_uuidBuckets.Data()[bucket] != kInvalidIndex) {
            const uint32_t existing = m_uuidBuckets.Data()[bucket];
            if (desired[existing].id == spec.id) {
                return Fail(ErrorCode::DuplicateKey, "uuid", i);
            }
            bucket = (bucket + 1u) & mask;
        }
        m_uuidBuckets.Data()[bucket] = i;
        m_parentSpecIdx.Data()[i] = kInvalidIndex;
        m_hasChild.Data()[i] = 0u;
        m_visitState.Data()[i] = 0u;
        m_depth.Data()[i] = 0u;
    }

    // Pass 2: Resolve parent references (and optional Attributes::target references) in O(N).
    for (uint32_t i = 0; i < count; ++i) {
        const EntitySpec& spec = desired[i];
        if (spec.parent.Valid()) {
            if (spec.parent == spec.id) {
                return Fail(ErrorCode::CyclicDependency, "self parent", i);
            }
            const uint32_t parentIdx = LookupDesired(desired, spec.parent);
            if (parentIdx == kInvalidIndex) {
                return Fail(ErrorCode::MissingDependency, "parent", i);
            }
            m_parentSpecIdx.Data()[i] = parentIdx;
            m_hasChild.Data()[parentIdx] = 1u;
        }
        if (options.validateTargets && spec.data.target.Valid()) {
            if (LookupDesired(desired, spec.data.target) == kInvalidIndex) {
                return Fail(ErrorCode::MissingDependency, "target", i);
            }
        }
    }

    // Pass 3: Iterative DFS cycle detection & exact hierarchy depth bound check (O(N), zero recursion).
    uint32_t effectiveMaxDepth = worldCapacity - 1u;
    if (options.maxHierarchyDepth > 0u && options.maxHierarchyDepth < effectiveMaxDepth) {
        effectiveMaxDepth = options.maxHierarchyDepth;
    }
    if (effectiveMaxDepth > UINT16_MAX) {
        effectiveMaxDepth = UINT16_MAX;
    }

    uint32_t maxObservedDepth = 0u;
    for (uint32_t i = 0; i < count; ++i) {
        if (m_visitState.Data()[i] == 2u) {
            continue;
        }
        uint32_t stackSize = 0u;
        uint32_t cur = i;
        while (cur != kInvalidIndex && m_visitState.Data()[cur] == 0u) {
            m_visitState.Data()[cur] = 1u;
            m_dfsStack.Data()[stackSize++] = cur;
            cur = m_parentSpecIdx.Data()[cur];
        }
        if (cur != kInvalidIndex && m_visitState.Data()[cur] == 1u) {
            return Fail(ErrorCode::CyclicDependency, "hierarchy", cur);
        }
        uint32_t nextDepth = (cur == kInvalidIndex) ? 0u : (m_depth.Data()[cur] + 1u);
        while (stackSize > 0u) {
            const uint32_t node = m_dfsStack.Data()[--stackSize];
            if (nextDepth > effectiveMaxDepth) {
                return Fail(ErrorCode::OutOfCapacity, "hierarchy depth", node);
            }
            m_depth.Data()[node] = nextDepth;
            m_visitState.Data()[node] = 2u;
            if (nextDepth > maxObservedDepth) {
                maxObservedDepth = nextDepth;
            }
            ++nextDepth;
        }
    }
    stats.maxDepth = maxObservedDepth;

    // Pass 4: Deterministic O(N) counting sort by depth -> strictly parent-before-child topological order.
    for (uint32_t d = 0; d <= maxObservedDepth + 1u; ++d) {
        m_depthCounts.Data()[d] = 0u;
    }
    for (uint32_t i = 0; i < count; ++i) {
        ++m_depthCounts.Data()[m_depth.Data()[i] + 1u];
    }
    for (uint32_t d = 1u; d <= maxObservedDepth; ++d) {
        m_depthCounts.Data()[d] += m_depthCounts.Data()[d - 1u];
    }
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t pos = m_depthCounts.Data()[m_depth.Data()[i]]++;
        m_topoOrder.Data()[pos] = i;
    }

    // Pass 5: Pre-verify composed world matrix finiteness (and optional parent invertibility) parent-before-child.
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t idx = m_topoOrder.Data()[k];
        const uint32_t pIdx = m_parentSpecIdx.Data()[idx];
        const Transform2D worldM = (pIdx == kInvalidIndex)
                                       ? desired[idx].local
                                       : m_worldMatrices.Data()[pIdx].Compose(desired[idx].local);
        if (!Hierarchy::Finite(worldM)) {
            return Fail(ErrorCode::Overflow, "world matrix", idx);
        }
        if (options.requireInvertibleParents && m_hasChild.Data()[idx] != 0u) {
            Transform2D inv;
            if (!worldM.TryInverse(inv) || !Hierarchy::Finite(inv)) {
                return Fail(ErrorCode::SingularMatrix, "parent matrix", idx);
            }
        }
        m_worldMatrices.Data()[idx] = worldM;
    }

    return stats;
}

Result<SyncStats> SyncPlanner::PlanAgainstWorld(const SceneWorld& world, Span<const EntitySpec> desired,
                                                SyncOptions options) {
    const uint32_t worldCapacity = world.Entities().Capacity();
    if (!worldCapacity) {
        return Fail(ErrorCode::InvalidState, "uninitialized world");
    }
    if (!world.CanReplace()) {
        return Fail(ErrorCode::InvalidState, "structural boundary");
    }
    if (options.rejectPendingCommands && !world.Pending().IsEmpty()) {
        return Fail(ErrorCode::InvalidState, "pending commands");
    }

    Result<SyncStats> validated = RunCandidateValidation(desired, worldCapacity, options);
    if (!validated) {
        return validated;
    }
    SyncStats stats = validated.Value();

    const uint32_t high = world.Entities().HighWaterMark();
    for (uint32_t s = 0; s < high; ++s) {
        m_retainedSlots.Data()[s] = 0u;
    }
    m_removedHandles.Clear();

    const uint32_t count = static_cast<uint32_t>(desired.Size());
    for (uint32_t i = 0; i < count; ++i) {
        const EntityHandle existing = world.Resolve(desired[i].id);
        m_existingHandles.Data()[i] = existing;
        if (existing.IsValid()) {
            m_retainedSlots.Data()[existing.Index()] = 1u;
            ++stats.retainedCount;
        } else {
            ++stats.spawnedCount;
        }
    }

    uint32_t reusableRemovedSlots = 0u;
    for (uint32_t s = 0; s < high; ++s) {
        const EntityHandle h = world.Entities().At(s);
        if (h.IsValid() && m_retainedSlots.Data()[s] == 0u) {
            (void)m_removedHandles.TryPushBack(h);
            if (!world.Entities().WillRetireOnDestroy(h)) {
                ++reusableRemovedSlots;
            }
        }
    }
    stats.removedCount = static_cast<uint32_t>(m_removedHandles.Size());
    if (stats.removedCount > 0u) {
        stats.destroyBatches =
            (stats.removedCount + DeferredQueue::kInlineCapacity - 1u) / DeferredQueue::kInlineCapacity;
    }

    // Verify available slots INCLUDING retired-slot attrition before touching any live entity.
    const uint32_t availableAfterRemovals = world.Entities().AvailableCount() + reusableRemovedSlots;
    if (stats.spawnedCount > availableAfterRemovals) {
        return Fail(ErrorCode::OutOfCapacity, "entity slots", stats.spawnedCount);
    }

    return stats;
}

Result<SyncStats> SyncPlanner::Validate(Span<const EntitySpec> desired, uint32_t worldCapacity, SyncOptions options) {
    return RunCandidateValidation(desired, worldCapacity, options);
}

Result<SyncStats> SyncPlanner::Prepare(const SceneWorld& world, Span<const EntitySpec> desired, SyncOptions options) {
    return PlanAgainstWorld(world, desired, options);
}

Result<SyncStats> SyncPlanner::Sync(SceneWorld& world, Span<const EntitySpec> desired, SyncOptions options) {
    if (m_dispatchingDestroy || world.m_dispatchingDestroy) {
        return Fail(ErrorCode::InvalidState, "destroy notifications");
    }
    Result<SyncStats> planned = PlanAgainstWorld(world, desired, options);
    if (!planned) {
        return planned;
    }
    SyncStats stats = planned.Value();
    const uint32_t count = static_cast<uint32_t>(desired.Size());

    {
        // Preflight passed completely; from this point every operation is guaranteed non-failing.
        FlagGuard guard(world.m_committing);

        // Phase A: Detach any retained entity whose current parent is removed or changing.
        // This protects surviving children when their old parent is destroyed AND breaks any
        // parent-child inversion (e.g., A->B becoming B->A) before reparenting.
        for (uint32_t i = 0; i < count; ++i) {
            const EntityHandle h = m_existingHandles.Data()[i];
            if (!h.IsValid()) {
                continue;
            }
            const HierarchyComponent* node = world.m_tree.Get(h);
            if (!node || !node->parent.IsValid()) {
                continue;
            }
            const EntityUUID curParentUuid = world.Id(node->parent);
            const bool parentRemoved = (m_retainedSlots.Data()[node->parent.Index()] == 0u);
            if (parentRemoved || !(curParentUuid == desired[i].parent)) {
                (void)world.m_tree.SetParent(h, {});
                if (parentRemoved) {
                    ++stats.detachedBeforeRemoveCount;
                }
                if (!desired[i].parent.Valid()) {
                    ++stats.reparentedCount;
                }
            }
        }

        // Phase B: Destroy all removed entities atomically (child-before-parent, no intermediate publish).
        m_destroyedUuids.Clear();
        for (size_t r = 0; r < m_removedHandles.Size(); ++r) {
            const EntityHandle victim = m_removedHandles.Data()[r];
            if (world.m_tree.Get(victim)) {
                world.DestroySubtreeInSync(victim, m_destroyedUuids);
            }
        }

        // Phase C: Spawn new entities in topological order (slots & uniqueness already proven).
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t idx = m_topoOrder.Data()[k];
            if (m_existingHandles.Data()[idx].IsValid()) {
                continue;
            }
            const EntitySpec& spec = desired[idx];
            m_existingHandles.Data()[idx] = world.SpawnEntityInSync(spec.id, spec.data, spec.local);
        }

        // Phase D: Link hierarchy parent-before-child in topological order.
        for (uint32_t k = 0; k < count; ++k) {
            const uint32_t idx = m_topoOrder.Data()[k];
            const EntityHandle h = m_existingHandles.Data()[idx];
            const uint32_t pIdx = m_parentSpecIdx.Data()[idx];
            const EntityHandle desiredParent =
                (pIdx == kInvalidIndex) ? EntityHandle{} : m_existingHandles.Data()[pIdx];
            const HierarchyComponent* node = world.m_tree.Get(h);
            if (node && node->parent != desiredParent) {
                (void)world.m_tree.SetParent(h, desiredParent);
                ++stats.reparentedCount;
            }
        }

        // Phase E: Update local transforms and attributes ONLY for retained entities whose values changed.
        for (uint32_t i = 0; i < count; ++i) {
            const EntityHandle h = m_existingHandles.Data()[i];
            const EntitySpec& spec = desired[i];
            const HierarchyComponent* node = world.m_tree.Get(h);
            if (node && TransformBitDifferent(node->local, spec.local)) {
                (void)world.m_tree.SetLocal(h, spec.local);
                ++stats.localUpdatedCount;
            }
            const Attributes* curData = world.m_attributes.Get(h);
            if (curData && (curData->score != spec.data.score || !(curData->target == spec.data.target))) {
                world.UpdateAttributesInSync(h, spec.data);
                ++stats.dataUpdatedCount;
            }
        }

        // Phase F: Refresh hierarchy (guaranteed finite by preflight).
        Result<unsigned> refreshed = world.Refresh();
        if (!refreshed) {
            return refreshed.GetError();
        }
        stats.refreshedCount = refreshed.Value();
    }

    // Phase G: the commit is visible. Pin the world and the UUID queue until delivery finishes.
    if (world.onDestroy && !m_destroyedUuids.IsEmpty()) {
        FlagGuard pinQueue(m_dispatchingDestroy);
        FlagGuard pinWorld(world.m_dispatchingDestroy);
        for (size_t d = 0; d < m_destroyedUuids.Size() && world.onDestroy; ++d) {
            world.onDestroy.Invoke(m_destroyedUuids.Data()[d]);
        }
    }

    return stats;
}

Result<SyncStats> SyncPlanner::PopulateCandidate(SceneWorld& candidate, Span<const EntitySpec> desired,
                                                 SyncOptions options) {
    if (candidate.Entities().AliveCount() != 0u) {
        return Fail(ErrorCode::InvalidState, "candidate not empty");
    }
    return Sync(candidate, desired, options);
}

} // namespace nova::scene
