#pragma once
#include "world.hpp"

namespace nova::scene {

// Desired authoritative entity entry for single-pass O(N) preflight and atomic sync.
struct EntitySpec {
    EntityUUID id{};
    EntityUUID parent{};
    Transform2D local{};
    Attributes data{};
};

struct SyncOptions {
    // 0 selects (worldCapacity - 1), the maximum acyclic depth for the world.
    uint32_t maxHierarchyDepth = 0;
    // When true, every valid Attributes::target must resolve within the desired roster.
    bool validateTargets = false;
    // When true, every node that has at least one child must have an invertible composed world matrix.
    bool requireInvertibleParents = false;
    // When true, Sync/Prepare rejects a world that still holds uncommitted DeferredQueue commands.
    bool rejectPendingCommands = true;
};

struct SyncStats {
    uint32_t desiredCount = 0;
    uint32_t retainedCount = 0;
    uint32_t removedCount = 0;
    uint32_t spawnedCount = 0;
    uint32_t reparentedCount = 0;
    uint32_t detachedBeforeRemoveCount = 0;
    uint32_t localUpdatedCount = 0;
    uint32_t dataUpdatedCount = 0;
    uint32_t refreshedCount = 0;
    uint32_t maxDepth = 0;
    // Equivalent 32-command DeferredQueue sub-batches represented by removedCount;
    // Sync commits all removals atomically without publishing between sub-batches.
    uint32_t destroyBatches = 0;
};

// Reusable O(N) UUID index, hierarchy preflight, and atomic structural sync planner.
// All working storage lives in the supplied AllocatorContext (safe on a 64 KiB WASM stack).
// Reserve once per world capacity for zero steady-state heap allocations during fixed-step sync.
class SyncPlanner {
public:
    explicit SyncPlanner(AllocatorContext allocator) noexcept;
    SyncPlanner(const SyncPlanner&) = delete;
    SyncPlanner& operator=(const SyncPlanner&) = delete;

    // Pre-allocates working columns for worlds up to `maxCapacity` entities.
    // On OOM, releases all partial buffers so retained bytes stay 0.
    [[nodiscard]] Result<void> Reserve(uint32_t maxCapacity);
    [[nodiscard]] uint32_t Capacity() const noexcept {
        return m_capacity;
    }

    // Standalone O(N) candidate preflight (for ValidateSceneActors / candidate builders).
    // Validates capacity, non-zero 128-bit UUIDs, UUID uniqueness via open-addressed hash table,
    // parent existence, cycle freedom, depth bound, optional target & invertible-parent checks,
    // local transform finiteness, and topological composed world-matrix finiteness.
    [[nodiscard]] Result<SyncStats> Validate(Span<const EntitySpec> desired, uint32_t worldCapacity,
                                             SyncOptions options = {});

    // Read-only single-pass preflight against a live SceneWorld (does not mutate `world`).
    // Verifies CanReplace(), pending command barrier, retired-slot availability, and full candidate validity.
    [[nodiscard]] Result<SyncStats> Prepare(const SceneWorld& world, Span<const EntitySpec> desired,
                                            SyncOptions options = {});

    // Atomically synchronizes `world` to match `desired` after full single-pass preflight.
    // Any preflight failure leaves `world` (handles, hierarchy, ComponentPool reverse index,
    // WorldKey, and SnapshotReaders) untouched and fires 0 onDestroy callbacks.
    // On success:
    //   1. Detaches retained entities whose parent is removed or changing (protects surviving children
    //      from parent-delete cascade and breaks parent-child inversions).
    //   2. Destroys all removed entities atomically without publishing between 32-entry sub-batches.
    //   3. Spawns new entities in topological order (parent before child).
    //   4. Links parents in topological order (parent before child).
    //   5. Updates local transforms ONLY for retained entities whose matrix changed, and Attributes
    //      ONLY when score/target changed.
    //   6. Refreshes hierarchy, releases m_committing guard, and invokes onDestroy (child-before-parent).
    [[nodiscard]] Result<SyncStats> Sync(SceneWorld& world, Span<const EntitySpec> desired,
                                         SyncOptions options = {});

    // Validates and populates a freshly initialized, empty candidate SceneWorld.
    [[nodiscard]] Result<SyncStats> PopulateCandidate(SceneWorld& candidate, Span<const EntitySpec> desired,
                                                      SyncOptions options = {});

private:
    static constexpr uint32_t kInvalidIndex = UINT32_MAX;

    void ResetBuffers() noexcept;
    [[nodiscard]] Result<void> EnsureReserved(uint32_t worldCapacity);
    [[nodiscard]] uint32_t LookupDesired(Span<const EntitySpec> desired, EntityUUID id) const noexcept;
    [[nodiscard]] Result<SyncStats> RunCandidateValidation(Span<const EntitySpec> desired, uint32_t worldCapacity,
                                                           SyncOptions options);
    [[nodiscard]] Result<SyncStats> PlanAgainstWorld(const SceneWorld& world, Span<const EntitySpec> desired,
                                                     SyncOptions options);

    AllocatorContext m_alloc;
    uint32_t m_capacity = 0;
    uint32_t m_bucketCount = 0;
    bool m_dispatchingDestroy = false;
    Array<uint32_t> m_uuidBuckets;
    Array<uint32_t> m_parentSpecIdx;
    Array<uint8_t> m_hasChild;
    Array<uint8_t> m_visitState;
    Array<uint32_t> m_depth;
    Array<uint32_t> m_depthCounts;
    Array<uint32_t> m_topoOrder;
    Array<uint32_t> m_dfsStack;
    Array<Transform2D> m_worldMatrices;
    Array<EntityHandle> m_existingHandles;
    Array<uint8_t> m_retainedSlots;
    Array<EntityHandle> m_removedHandles;
    Array<EntityUUID> m_destroyedUuids;
};

} // namespace nova::scene
