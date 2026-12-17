#pragma once
#include "../components/component_pool.hpp"
#include "../hierarchy/hierarchy.hpp"
#include "../tick/timeline.hpp"
#include "entity.hpp"

namespace nova {
namespace scene {
class SyncPlanner;
} // namespace scene
struct Attributes {
    int32_t score = 0;
    EntityUUID target{};
};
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
class SceneWorld {
public:
    SceneWorld(WorldKey key, AllocatorContext alloc, uint32_t capacity = kMaxEntities)
        : m_alloc(alloc), m_capacity(capacity), m_entities(0, key), m_ids(alloc), m_uuidBuckets(alloc),
          m_targetLinks(alloc), m_targetBuckets(alloc), m_attributes(m_entities, alloc) {}
    [[nodiscard]] Result<void> Initialize();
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
    Span<const StructuralCommand> Pending() const {
        return m_queue.Pending();
    }
    bool CanReplace() const;
    Timeline time;
    Callback<void(EntityUUID)> onDestroy;

private:
    static constexpr uint32_t kInvalidSlot = UINT32_MAX;
    struct TargetLink {
        uint32_t prev = kInvalidSlot;
        uint32_t next = kInvalidSlot;
    };
    friend class WorldManager;
    friend class Timeline;
    friend class scene::SyncPlanner;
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
    Hierarchy m_tree;
    Hierarchy m_candidate;
    DeferredQueue m_queue;
    bool m_committing = false;
    bool m_stepping = false;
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
    [[nodiscard]] Result<WorldKey> Restore(WorldKey current, StringView json);

private:
    struct Slot {
        uint64_t generation = 0;
        Unique<SceneWorld> instance;
        Completion pending{};
        WorldTicket pendingWorld{};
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
