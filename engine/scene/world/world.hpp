#pragma once
#include "../components/component_pool.hpp"
#include "../components/components_2d.hpp"
#include "../hierarchy/hierarchy.hpp"
#include "entity.hpp"
#include "spatial_query.hpp"

namespace nova {
class Timeline;
namespace scene {
class SyncPlanner;
struct PrefabWorldTransaction;
struct SpawnRollbackMark {
    uint32_t highWater = 0u;
    uint32_t dirtyRootsSize = 0u;
    bool anyDirty = false;
    bool dirtyRootsFull = false;
};
} // namespace scene

enum class EditKind : uint8_t { Destroy, Reparent };
struct StructuralCommand {
    EditKind kind = EditKind::Destroy;
    EntityHandle subject{};
    EntityHandle parent{};
    uint64_t sequence = 0;
};
class DeferredQueue {
public:
    static constexpr uint32_t kInlineCapacity = 32;
    Span<const StructuralCommand> Pending() const {
        return Span<const StructuralCommand>(PageData(m_write), m_size[m_write]);
    }
    [[nodiscard]] uint32_t Capacity() const noexcept {
        return m_limit;
    }

private:
    friend class SceneWorld;
    [[nodiscard]] Result<void> Reserve(AllocatorContext allocator, uint32_t pageCapacity);
    [[nodiscard]] Result<void> Push(StructuralCommand command);
    Span<const StructuralCommand> Freeze();
    void ClearPending() noexcept {
        m_size[m_write] = 0;
    }
    void ResetDynamic() noexcept {
        m_dynamic.Reset();
        m_limit = kInlineCapacity;
    }
    StructuralCommand* PageData(unsigned page) noexcept {
        return m_dynamic.Size() ? (m_dynamic.Data() + static_cast<size_t>(page) * m_limit) : m_inline[page].Data();
    }
    const StructuralCommand* PageData(unsigned page) const noexcept {
        return m_dynamic.Size() ? (m_dynamic.Data() + static_cast<size_t>(page) * m_limit) : m_inline[page].Data();
    }
    FixedArray<StructuralCommand, kInlineCapacity> m_inline[2];
    Array<StructuralCommand> m_dynamic;
    uint32_t m_limit = kInlineCapacity;
    unsigned m_size[2]{};
    unsigned m_write = 0;
    uint64_t m_next = 0;
};

struct Attributes {
    int32_t score = 0;
    EntityUUID target{};
};
namespace scene {
// Owner-thread scratch for a single speculative fixed step. The first columns are
// indexed by registry slot. Each component column instead follows its own dense
// order. Never persist this representation or expose candidate handles to callers.
class StepEntityState {
    friend class nova::SceneWorld;
    EntityUUID id{};
    Transform2D local{};
    uint32_t generation = 1;
    uint8_t tag = 0;
    bool retired = false;
    uint16_t parent = UINT16_MAX;
    uint16_t firstChild = UINT16_MAX;
    uint16_t prevSibling = UINT16_MAX;
    uint16_t nextSibling = UINT16_MAX;
    uint16_t depth = 0;
    uint16_t attributeSlot = 0;
    uint16_t metaSlot = 0;
    uint16_t prevSlot = 0;
    uint16_t spriteSlot = 0;
    uint16_t propsSlot = 0;
    // Splitting Attributes lets score occupy the padding before the aligned
    // owner and target, keeping the row compact on both pointer widths.
    int32_t score = 0;
    // Only row zero carries the scratch owner's identity. A different world
    // can reuse the same allocated array without changing its data address.
    const SceneWorld* sourceWorld = nullptr;
    EntityUUID target{};
    MetaComponent meta{};
    PrevTransform2DComponent prev{};
    Sprite2DComponent sprite{};
    EntityPropsComponent props{};
};
static_assert(kWorldEntityCapacityLimit < UINT16_MAX);
class StepCheckpoint {
    friend class nova::SceneWorld;
    const SceneWorld* owner = nullptr;
    const StepEntityState* rows = nullptr;
    WorldKey key = 0;
    uint64_t capture = 0;
    uint64_t nextCommand = 0;
    uint32_t high = 0;
    uint32_t attributes = 0;
    uint32_t metas = 0;
    uint32_t previous = 0;
    uint32_t sprites = 0;
    uint32_t props = 0;
};
} // namespace scene
struct SnapshotRow {
    EntityUUID id{};
    EntityUUID parent{};
    Transform2D local{};
    Attributes data{};
};
struct SnapshotPage {
    explicit SnapshotPage(AllocatorContext alloc) : rows(alloc) {}
    Array<SnapshotRow> rows;
    unsigned count = 0;
};
class SnapshotReader {
public:
    SnapshotReader() = default;
    explicit SnapshotReader(Shared<SnapshotPage> page) : m_page(std::move(page)) {}
    Span<const SnapshotRow> Rows() const {
        return m_page ? m_page->rows.AsSpan().First(m_page->count) : Span<const SnapshotRow>{};
    }
    bool IsValid() const noexcept {
        return static_cast<bool>(m_page);
    }
    uint32_t UseCount() const noexcept {
        return m_page.UseCount();
    }
    size_t ResidentBytes() const noexcept {
        return m_page ? (sizeof(SnapshotPage) + m_page->rows.Capacity() * sizeof(SnapshotRow)) : 0u;
    }
    void Reset() noexcept {
        m_page = {};
    }

private:
    Shared<SnapshotPage> m_page;
};
// The manager owns the world. References into mutable columns expire at the next commit.
// Only an immutable SnapshotReader may outlive Stop. The allocator outlives all readers.
// Timeline is decoupled from SceneWorld (opt-in via tick/timeline.hpp) so each world avoids ~12 KiB of dead storage.
class SceneWorld {
public:
    SceneWorld(WorldKey key, AllocatorContext alloc, uint32_t capacity = kMaxEntities)
        : m_alloc(alloc), m_capacity(capacity), m_entities(0, key), m_ids(alloc), m_uuidBuckets(alloc),
          m_targetLinks(alloc), m_targetBuckets(alloc), m_attributes(m_entities, alloc), m_meta(m_entities, alloc),
          m_prevTransforms(m_entities, alloc), m_sprites(m_entities, alloc), m_props(m_entities, alloc),
          m_spatialGrid(alloc) {}
    [[nodiscard]] Result<void> Initialize();
    [[nodiscard]] Result<void> Reserve2DComponents(uint32_t capacity = 0);
    AllocatorContext Allocator() const noexcept {
        return m_alloc;
    }
    WorldKey Key() const {
        return m_entities.Key();
    }
    const EntityRegistry& Entities() const {
        return m_entities;
    }
    const Hierarchy& Tree() const {
        return m_tree;
    }
    const Attributes* Data(EntityHandle h) const {
        return m_attributes.Get(h);
    }
    const ComponentPool<MetaComponent>& MetaPool() const noexcept {
        return m_meta;
    }
    ComponentPool<MetaComponent>& MetaPool() noexcept {
        return m_meta;
    }
    const ComponentPool<PrevTransform2DComponent>& PrevTransform2DPool() const noexcept {
        return m_prevTransforms;
    }
    ComponentPool<PrevTransform2DComponent>& PrevTransform2DPool() noexcept {
        return m_prevTransforms;
    }
    const ComponentPool<Sprite2DComponent>& Sprite2DPool() const noexcept {
        return m_sprites;
    }
    ComponentPool<Sprite2DComponent>& Sprite2DPool() noexcept {
        InvalidateSpatialGrid();
        return m_sprites;
    }
    const ComponentPool<EntityPropsComponent>& EntityPropsPool() const noexcept {
        return m_props;
    }
    ComponentPool<EntityPropsComponent>& EntityPropsPool() noexcept {
        InvalidateSpatialGrid();
        return m_props;
    }
    const MetaComponent* GetMeta(EntityHandle h) const noexcept {
        return m_meta.Get(h);
    }
    MetaComponent* GetMeta(EntityHandle h) noexcept {
        return m_meta.Get(h);
    }
    [[nodiscard]] Result<void> SetMeta(EntityHandle h, const MetaComponent& value);
    [[nodiscard]] Result<void> RemoveMeta(EntityHandle h);
    const PrevTransform2DComponent* GetPrevTransform2D(EntityHandle h) const noexcept {
        return m_prevTransforms.Get(h);
    }
    PrevTransform2DComponent* GetPrevTransform2D(EntityHandle h) noexcept {
        return m_prevTransforms.Get(h);
    }
    [[nodiscard]] Result<void> SetPrevTransform2D(EntityHandle h, const PrevTransform2DComponent& value);
    [[nodiscard]] Result<void> RemovePrevTransform2D(EntityHandle h);
    const Sprite2DComponent* GetSprite2D(EntityHandle h) const noexcept {
        return m_sprites.Get(h);
    }
    Sprite2DComponent* GetSprite2D(EntityHandle h) noexcept {
        InvalidateSpatialGrid();
        return m_sprites.Get(h);
    }
    [[nodiscard]] Result<void> SetSprite2D(EntityHandle h, const Sprite2DComponent& value);
    [[nodiscard]] Result<void> RemoveSprite2D(EntityHandle h);
    const EntityPropsComponent* GetEntityProps(EntityHandle h) const noexcept {
        return m_props.Get(h);
    }
    EntityPropsComponent* GetEntityProps(EntityHandle h) noexcept {
        InvalidateSpatialGrid();
        return m_props.Get(h);
    }
    [[nodiscard]] Result<void> SetEntityProps(EntityHandle h, const EntityPropsComponent& value);
    [[nodiscard]] Result<void> RemoveEntityProps(EntityHandle h);
    [[nodiscard]] Result<void> CapturePrevTransforms();
    // Requires a refreshed, published world with no pending commands, borrows
    // or eager destruction observers. Storage is reserved once at assembly.
    // Keep the scratch untouched through restore. Each successful capture
    // supersedes this world's previous checkpoint. All copies share one use.
    // Rejected capture/restore preconditions do not consume a valid checkpoint.
    [[nodiscard]] Result<void> CaptureStep(scene::StepCheckpoint& checkpoint,
                                           Array<scene::StepEntityState>& rows) const noexcept;
    [[nodiscard]] Result<void> RestoreStep(scene::StepCheckpoint& checkpoint,
                                           const Array<scene::StepEntityState>& rows) noexcept;

    EntityUUID Id(EntityHandle h) const {
        return m_entities.IsAlive(h) ? m_ids.Data()[h.Index()] : EntityUUID{};
    }
    EntityHandle Resolve(EntityUUID id) const;
    [[nodiscard]] Result<EntityHandle> Spawn(EntityUUID id, Attributes data = {}, Transform2D local = {});
    [[nodiscard]] Result<void> SetLocal(EntityHandle h, Transform2D local);
    [[nodiscard]] Result<void> SetParent(EntityHandle child, EntityHandle parent);
    [[nodiscard]] Result<void> ReparentKeepWorld(EntityHandle child, EntityHandle parent);
    [[nodiscard]] Result<unsigned> Refresh();
    [[nodiscard]] Result<void> Destroy(EntityRef ref);
    [[nodiscard]] Result<void> DeferParent(EntityRef child, EntityRef parent);
    [[nodiscard]] Result<void> Commit();
    [[nodiscard]] Result<void> DiscardPending();
    [[nodiscard]] Result<SnapshotReader> ReadSnapshot() const;
    // Single-source-of-truth authoritative world transform and 2D AABB resolution.
    // Handles dirty parent chains in exact top-down Refresh() order with zero heap allocation.
    [[nodiscard]] bool TryResolveEntityWorldMatrix(EntityHandle h, Transform2D& outMatrix) const noexcept;
    [[nodiscard]] bool TryComputeEntityWorldBounds(EntityHandle h, SpatialEntityBounds& outBounds) const noexcept;
    // Zero-allocation deterministic 2D spatial gameplay queries.
    // Results are strictly ordered by canonical EntityUUID (EntityHandle::Index() secondary tiebreak).
    [[nodiscard]] Result<SpatialQueryResult>
    QueryEntitiesInRect(const Rect2& rect, Span<EntityHandle> outHandles,
                        const SpatialQueryFilter& filter = {}) const noexcept;
    [[nodiscard]] Result<SpatialQueryResult>
    QueryEntitiesInRadius(Vec2 center, float radius, Span<EntityHandle> outHandles,
                          const SpatialQueryFilter& filter = {}) const noexcept;
    [[nodiscard]] Result<Optional<NearestEntityMatch>>
    FindNearestEntity(Vec2 origin, const SpatialQueryFilter& filter = {}) const noexcept;
    [[nodiscard]] Result<Optional<NearestEntityMatch>>
    FindNearestEntity(Vec2 origin, float maxRadius, const SpatialQueryFilter& filter = {}) const noexcept;
    Span<const StructuralCommand> Pending() const {
        return m_queue.Pending();
    }
    bool CanReplace() const;
    Callback<void(EntityUUID)> onDestroy;

private:
    static constexpr uint32_t kInvalidSlot = UINT32_MAX;
    static constexpr uint32_t kSpatialGridThreshold = 512u;
    struct SpatialGrid {
        explicit SpatialGrid(AllocatorContext alloc) : storage(alloc) {}
        Array<uint32_t> storage;
        uint32_t capacity = 0u;
        uint32_t bucketCount = 0u;
        uint32_t entryCap = 0u;
        uint32_t entryCount = 0u;
        uint32_t largeCount = 0u;
        uint32_t stamp = 0u;
        double cellSize = 64.0;
        double invCellSize = 1.0 / 64.0;
        bool built = false;
        bool dirty = true;
    };
    void InvalidateSpatialGrid() const noexcept {
        m_spatialGrid.dirty = true;
    }
    [[nodiscard]] uint64_t OccupiedSlotWord(uint32_t wordIdx, uint32_t high) const noexcept;
    [[nodiscard]] bool EnsureSpatialGridReady() const noexcept;
    [[nodiscard]] Result<Optional<NearestEntityMatch>>
    FindNearestEntityImpl(Vec2 origin, bool hasMaxRadius, float maxRadius,
                          const SpatialQueryFilter& filter) const noexcept;
    struct TargetLink {
        uint32_t prev = kInvalidSlot;
        uint32_t next = kInvalidSlot;
    };
    friend class WorldManager;
    friend class Timeline;
    friend class scene::SyncPlanner;
    friend struct scene::PrefabWorldTransaction;
    uint32_t AttributesAvailableCount() const noexcept {
        return static_cast<uint32_t>(m_attributes.Capacity() - m_attributes.Size());
    }
    scene::SpawnRollbackMark BeginSpawnTransaction() const noexcept {
        return {m_entities.HighWaterMark(), static_cast<uint32_t>(m_tree.m_dirtyRoots.Size()), m_tree.m_anyDirty,
                m_tree.m_dirtyRootsFull};
    }
    void RevertSpawnedEntities(Span<const EntityHandle> spawned, const scene::SpawnRollbackMark& mark) noexcept;
    bool AnyPoolBorrowed() const noexcept;
    // A post-commit observer may inspect a stable world, but cannot retire its own callback storage.
    bool CanRetire() const noexcept {
        return !m_dispatchingDestroy && CanReplace();
    }
    void RetireEntityComponents(EntityHandle h) noexcept;
    void InsertUuid(EntityUUID id, uint32_t slot) noexcept;
    void EraseUuid(EntityUUID id) noexcept;
    [[nodiscard]] EntityUUID TargetOfSlot(uint32_t slot) const noexcept;
    void EraseTargetBucket(uint32_t bucket) noexcept;
    void LinkTarget(uint32_t slot, EntityUUID target) noexcept;
    void UnlinkTarget(uint32_t slot, EntityUUID target) noexcept;
    void ClearIncomingTargets(EntityUUID id) noexcept;
    void DestroySubtreeInSync(EntityHandle root, Array<EntityUUID>& outDestroyed) noexcept;
    EntityHandle SpawnEntityInSync(EntityUUID id, Attributes data, Transform2D local) noexcept;
    void UpdateAttributesInSync(EntityHandle h, const Attributes& desired) noexcept;
    Result<void> Enqueue(StructuralCommand command);
    Result<void> CommitInternal();
    Result<void> Apply(const StructuralCommand& command, Hierarchy& tree, bool dry);
    AllocatorContext m_alloc;
    uint32_t m_capacity;
    EntityRegistry m_entities;
    Array<EntityUUID> m_ids;
    Array<uint32_t> m_uuidBuckets;
    Array<TargetLink> m_targetLinks;
    Array<uint32_t> m_targetBuckets;
    ComponentPool<Attributes> m_attributes;
    ComponentPool<MetaComponent> m_meta;
    ComponentPool<PrevTransform2DComponent> m_prevTransforms;
    ComponentPool<Sprite2DComponent> m_sprites;
    ComponentPool<EntityPropsComponent> m_props;
    Hierarchy m_tree;
    Hierarchy m_candidate;
    DeferredQueue m_queue;
    mutable SpatialGrid m_spatialGrid;
    // Owner-thread bookkeeping only, outside the simulation state we restore.
    mutable uint64_t m_stepCapture = 0;
    mutable bool m_stepRestorable = false;
    bool m_committing = false;
    bool m_dispatchingDestroy = false;
    bool m_stepping = false;
    bool m_inStep = false;
    bool m_stepQueueFailed = false;
};
struct Completion {
    uint64_t session = 0;
    EntityRef ref{};
    uint64_t request = 0;
    uint64_t version = 0;
    int32_t score = 0;
};
struct WorldTicket {
    uint64_t session = 0;
    WorldKey world = 0;
    uint64_t request = 0;
    uint64_t version = 0;
    bool operator==(const WorldTicket&) const = default;
};
class WorldManager {
public:
    static constexpr uint32_t kMaxWorldTicketsPerSlot = 16u;

    explicit WorldManager(AllocatorContext allocator, uint64_t session, uint64_t generation = 1);
    ~WorldManager();
    WorldManager(const WorldManager&) = delete;
    WorldManager& operator=(const WorldManager&) = delete;
    uint64_t Session() const noexcept {
        return m_session;
    }
    [[nodiscard]] Result<WorldKey> Create(uint32_t capacity = kMaxEntities);
    SceneWorld* Find(WorldKey key) const;
    [[nodiscard]] Result<void> Stop(WorldKey key);
    [[nodiscard]] Result<WorldKey> NextReplacementKey(WorldKey current) const;
    [[nodiscard]] Result<WorldKey> Replace(WorldKey current, Unique<SceneWorld>& candidate);
    [[nodiscard]] Result<Completion> Request(EntityRef ref, uint64_t version);
    [[nodiscard]] Result<void> Complete(Completion result);
    [[nodiscard]] Result<WorldTicket> BeginWorldRequest(WorldKey world, uint64_t version);
    [[nodiscard]] Result<void> ValidateWorldTicket(const WorldTicket& ticket) const;
    [[nodiscard]] Result<void> ConsumeWorldTicket(const WorldTicket& ticket);
    [[nodiscard]] Result<void> CancelWorldTicket(const WorldTicket& ticket);
    [[nodiscard]] uint32_t ActiveWorldTicketCount(WorldKey world) const noexcept;
    [[nodiscard]] Result<WorldKey> Restore(WorldKey current, StringView json);

private:
    struct PendingWorldTicket {
        uint64_t request = 0;
        uint64_t version = 0;
    };
    struct Slot {
        uint64_t generation = 0;
        Unique<SceneWorld> instance;
        Completion pending{};
        FixedArray<PendingWorldTicket, kMaxWorldTicketsPerSlot> pendingWorlds{};

        void ClearWorldTickets() noexcept {
            for (uint32_t i = 0; i < kMaxWorldTicketsPerSlot; ++i) {
                pendingWorlds[i] = {};
            }
        }
    };
    static constexpr unsigned kSlots = 8;
    const Slot* MatchConst(WorldKey key) const;
    Slot* Match(WorldKey key);
    AllocatorContext m_allocator;
    uint64_t m_session = 0;
    uint64_t m_request = 0;
    FixedArray<Slot, kSlots> m_slots;
};
} // namespace nova
