#include "world.hpp"
#include <string.h>

namespace nova {
namespace {
constexpr uint32_t kMaxAutoDeferredCapacity = 4096u;
uint32_t ComputeBucketCount(uint32_t capacity) noexcept {
    uint32_t buckets = 8u;
    const uint32_t target = capacity * 2u;
    while (buckets < target) {
        buckets <<= 1u;
    }
    return buckets;
}
void SiftDownSnapshotRows(SnapshotRow* rows, uint32_t start, uint32_t end) noexcept {
    uint32_t root = start;
    while (root * 2u + 1u < end) {
        const uint32_t child = root * 2u + 1u;
        uint32_t swapIdx = root;
        if (rows[swapIdx].id.Before(rows[child].id)) {
            swapIdx = child;
        }
        if (child + 1u < end && rows[swapIdx].id.Before(rows[child + 1u].id)) {
            swapIdx = child + 1u;
        }
        if (swapIdx == root) {
            return;
        }
        const SnapshotRow tmp = rows[root];
        rows[root] = rows[swapIdx];
        rows[swapIdx] = tmp;
        root = swapIdx;
    }
}
void SortSnapshotRows(SnapshotRow* rows, uint32_t count) noexcept {
    if (count < 2u) {
        return;
    }
    for (uint32_t start = count / 2u; start > 0u; --start) {
        SiftDownSnapshotRows(rows, start - 1u, count);
    }
    for (uint32_t end = count - 1u; end > 0u; --end) {
        const SnapshotRow tmp = rows[end];
        rows[end] = rows[0];
        rows[0] = tmp;
        SiftDownSnapshotRows(rows, 0u, end);
    }
}
} // namespace
WorldManager::WorldManager(AllocatorContext allocator, uint64_t session, uint64_t generation)
    : m_allocator(allocator), m_session(session) {
    for (unsigned i = 0; i < kSlots; ++i) {
        m_slots[i].generation = generation;
    }
}
WorldManager::~WorldManager() {
    FixedArray<Unique<SceneWorld>, kSlots> retired;
    for (unsigned i = 0; i < kSlots; ++i) {
        if (m_slots[i].instance) {
            ++m_slots[i].generation;
            m_slots[i].pending = {};
            m_slots[i].pendingWorld = {};
            retired[i] = std::move(m_slots[i].instance);
        }
    }
}
Result<WorldKey> WorldManager::Create(uint32_t capacity) {
    if (!capacity || capacity > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidArgument, "world capacity");
    }
    if (!m_session) {
        return scene::Fail(ErrorCode::InvalidArgument, "session");
    }
    for (unsigned i = 0; i < kSlots; ++i) {
        Slot& slot = m_slots[i];
        const WorldKey key = PackWorld(static_cast<uint16_t>(i + 1), slot.generation);
        if (!key || slot.instance) {
            continue;
        }
        Unique<SceneWorld> world = MakeUnique<SceneWorld>(m_allocator, key, m_allocator, capacity);
        if (!world) {
            return scene::Fail(ErrorCode::OutOfMemory, "world");
        }
        Result<void> init = world->Initialize();
        if (!init) {
            return init.GetError();
        }
        slot.instance = std::move(world);
        return key;
    }
    return scene::Fail(ErrorCode::OutOfCapacity, "world slots");
}
SceneWorld* WorldManager::Find(WorldKey key) const {
    const unsigned id = key & 0xffff;
    if (!id || id > kSlots) {
        return nullptr;
    }
    const Slot& slot = m_slots[id - 1];
    return slot.generation == (key >> 16) ? slot.instance.Get() : nullptr;
}
const WorldManager::Slot* WorldManager::MatchConst(WorldKey key) const {
    return Find(key) ? &m_slots[(key & 0xffff) - 1] : nullptr;
}
WorldManager::Slot* WorldManager::Match(WorldKey key) {
    return Find(key) ? &m_slots[(key & 0xffff) - 1] : nullptr;
}
Result<void> WorldManager::Stop(WorldKey key) {
    Slot* slot = Match(key);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "old world");
    }
    if (!slot->instance->CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "world in use");
    }
    // Invalidate before releasing any callbacks. Generation 2^48 is a permanently retired slot.
    ++slot->generation;
    slot->pending = {};
    slot->pendingWorld = {};
    Unique<SceneWorld> retired = std::move(slot->instance);
    return {};
}
Result<WorldKey> WorldManager::NextReplacementKey(WorldKey current) const {
    const Slot* slot = MatchConst(current);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "world");
    }
    if (!slot->instance->CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "replace barrier");
    }
    const WorldKey next = PackWorld(static_cast<uint16_t>(current & 0xffff), slot->generation + 1);
    if (!next) {
        return scene::Fail(ErrorCode::Overflow, "world generation");
    }
    return next;
}
Result<WorldKey> WorldManager::Replace(WorldKey current, Unique<SceneWorld>& candidate) {
    Slot* slot = Match(current);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "world");
    }
    if (!slot->instance->CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "replace barrier");
    }
    if (!candidate || !candidate->CanReplace() || !candidate->Entities().Capacity()) {
        return scene::Fail(ErrorCode::InvalidArgument, "candidate");
    }
    const WorldKey next = PackWorld(static_cast<uint16_t>(current & 0xffff), slot->generation + 1);
    if (!next) {
        return scene::Fail(ErrorCode::Overflow, "world generation");
    }
    if (candidate->Key() != next) {
        return scene::Fail(ErrorCode::InvalidHandle, "candidate key");
    }
    // Invalidate old key & clear pending tickets BEFORE destroying the old world.
    Unique<SceneWorld> old = std::move(slot->instance);
    ++slot->generation;
    slot->pending = {};
    slot->pendingWorld = {};
    slot->instance = std::move(candidate);
    return next;
}
Result<WorldTicket> WorldManager::BeginWorldRequest(WorldKey world, uint64_t version) {
    Slot* slot = Match(world);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "request");
    }
    if (m_request == UINT64_MAX) {
        return scene::Fail(ErrorCode::Overflow, "request");
    }
    slot->pendingWorld = {m_session, world, ++m_request, version};
    return slot->pendingWorld;
}
Result<void> WorldManager::ValidateWorldTicket(const WorldTicket& ticket) const {
    if (ticket.session != m_session) {
        return scene::Fail(ErrorCode::CrossContext, "session");
    }
    const Slot* slot = MatchConst(ticket.world);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "old world");
    }
    const WorldTicket& expected = slot->pendingWorld;
    if (!ticket.request || ticket.request != expected.request || ticket.world != expected.world ||
        ticket.version != expected.version) {
        return scene::Fail(ErrorCode::StaleLease, "request or version");
    }
    if (!slot->instance->CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "owner barrier");
    }
    return {};
}
Result<void> WorldManager::ConsumeWorldTicket(const WorldTicket& ticket) {
    Result<void> valid = ValidateWorldTicket(ticket);
    if (!valid) {
        return valid;
    }
    Slot* slot = Match(ticket.world);
    slot->pendingWorld = {};
    return {};
}
Result<Completion> WorldManager::Request(EntityRef ref, uint64_t version) {
    Slot* slot = Match(ref.world);
    if (!slot || !slot->instance->m_entities.IsAlive(ref.local)) {
        return scene::Fail(ErrorCode::InvalidHandle, "request");
    }
    if (m_request == UINT64_MAX) {
        return scene::Fail(ErrorCode::Overflow, "request");
    }
    // One latest-wins background request per world.
    slot->pending = {m_session, ref, ++m_request, version, 0};
    return slot->pending;
}
Result<void> WorldManager::Complete(Completion result) {
    if (result.session != m_session) {
        return scene::Fail(ErrorCode::CrossContext, "session");
    }
    Slot* slot = Match(result.ref.world);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "old world");
    }
    const Completion& expected = slot->pending;
    if (!result.request || result.request != expected.request || result.ref != expected.ref ||
        result.version != expected.version) {
        return scene::Fail(ErrorCode::StaleLease, "request or version");
    }
    Attributes* data = slot->instance->m_attributes.Get(result.ref.local);
    if (!data) {
        return scene::Fail(ErrorCode::InvalidHandle, "old entity");
    }
    if (!slot->instance->CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "owner barrier");
    }
    data->score = result.score;
    slot->pending = {};
    return {};
}
Result<void> SceneWorld::Initialize() {
    if (m_entities.Capacity()) {
        // Retry an interrupted component allocation without resetting a live tree.
        return m_attributes.Reserve(m_capacity);
    }
    if (!m_capacity || m_capacity > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidArgument, "world capacity");
    }
    auto resetPartial = [this]() noexcept {
        m_ids.Reset();
        m_tree.m_nodes.Reset();
        m_candidate.m_nodes.Reset();
        m_uuidBuckets.Reset();
        m_targetLinks.Reset();
        m_targetBuckets.Reset();
        m_queue.ResetDynamic();
    };
    const uint32_t buckets = ComputeBucketCount(m_capacity);
    m_tree.m_nodes = Array<HierarchyComponent>(m_alloc);
    m_candidate.m_nodes = Array<HierarchyComponent>(m_alloc);
    if (!scene::PrepareColumn(m_ids, m_capacity) || !scene::PrepareColumn(m_tree.m_nodes, m_capacity) ||
        !scene::PrepareColumn(m_candidate.m_nodes, m_capacity) ||
        !scene::PrepareColumn(m_uuidBuckets, buckets, kInvalidSlot) ||
        !scene::PrepareColumn(m_targetLinks, m_capacity) ||
        !scene::PrepareColumn(m_targetBuckets, buckets, kInvalidSlot)) {
        resetPartial();
        return scene::Fail(ErrorCode::OutOfMemory, "world columns");
    }
    if (m_capacity > kMaxEntities) {
        const uint32_t deferredCap = m_capacity <= kMaxAutoDeferredCapacity ? m_capacity : kMaxAutoDeferredCapacity;
        Result<void> queued = m_queue.Reserve(m_alloc, deferredCap);
        if (!queued) {
            resetPartial();
            return queued.GetError();
        }
    }
    Result<void> prepared = m_entities.PrepareWorldSlots(m_capacity, m_alloc);
    if (!prepared) {
        resetPartial();
        return prepared.GetError();
    }
    time.BindAllocator(m_alloc);
    return m_attributes.Reserve(m_capacity);
}
bool SceneWorld::CanReplace() const {
    return !m_committing && !m_stepping && !m_attributes.Borrowed();
}
void SceneWorld::InsertUuid(EntityUUID id, uint32_t slot) noexcept {
    const uint32_t mask = static_cast<uint32_t>(m_uuidBuckets.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashKey(id)) & mask;
    while (m_uuidBuckets.Data()[bucket] != kInvalidSlot) {
        bucket = (bucket + 1u) & mask;
    }
    m_uuidBuckets.Data()[bucket] = slot;
}
void SceneWorld::EraseUuid(EntityUUID id) noexcept {
    if (!id.Valid() || m_uuidBuckets.IsEmpty()) {
        return;
    }
    const uint32_t mask = static_cast<uint32_t>(m_uuidBuckets.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashKey(id)) & mask;
    while (m_uuidBuckets.Data()[bucket] != kInvalidSlot) {
        const uint32_t slot = m_uuidBuckets.Data()[bucket];
        if (m_ids.Data()[slot] == id) {
            uint32_t hole = bucket;
            uint32_t next = (hole + 1u) & mask;
            while (m_uuidBuckets.Data()[next] != kInvalidSlot) {
                const uint32_t nextSlot = m_uuidBuckets.Data()[next];
                const uint32_t ideal = static_cast<uint32_t>(HashKey(m_ids.Data()[nextSlot])) & mask;
                if (((hole - ideal) & mask) < ((next - ideal) & mask)) {
                    m_uuidBuckets.Data()[hole] = nextSlot;
                    hole = next;
                }
                next = (next + 1u) & mask;
            }
            m_uuidBuckets.Data()[hole] = kInvalidSlot;
            return;
        }
        bucket = (bucket + 1u) & mask;
    }
}
EntityUUID SceneWorld::TargetOfSlot(uint32_t slot) const noexcept {
    const Attributes* row = m_attributes.Get(m_entities.At(slot));
    return row ? row->target : EntityUUID{};
}
void SceneWorld::EraseTargetBucket(uint32_t bucket) noexcept {
    const uint32_t mask = static_cast<uint32_t>(m_targetBuckets.Size() - 1u);
    uint32_t hole = bucket;
    uint32_t next = (hole + 1u) & mask;
    while (m_targetBuckets.Data()[next] != kInvalidSlot) {
        const uint32_t nextSlot = m_targetBuckets.Data()[next];
        const uint32_t ideal = static_cast<uint32_t>(HashKey(TargetOfSlot(nextSlot))) & mask;
        if (((hole - ideal) & mask) < ((next - ideal) & mask)) {
            m_targetBuckets.Data()[hole] = nextSlot;
            hole = next;
        }
        next = (next + 1u) & mask;
    }
    m_targetBuckets.Data()[hole] = kInvalidSlot;
}
void SceneWorld::LinkTarget(uint32_t slot, EntityUUID target) noexcept {
    if (!target.Valid() || m_targetBuckets.IsEmpty()) {
        return;
    }
    const uint32_t mask = static_cast<uint32_t>(m_targetBuckets.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashKey(target)) & mask;
    while (m_targetBuckets.Data()[bucket] != kInvalidSlot) {
        const uint32_t head = m_targetBuckets.Data()[bucket];
        if (TargetOfSlot(head) == target) {
            m_targetLinks.Data()[slot] = {kInvalidSlot, head};
            m_targetLinks.Data()[head].prev = slot;
            m_targetBuckets.Data()[bucket] = slot;
            return;
        }
        bucket = (bucket + 1u) & mask;
    }
    m_targetLinks.Data()[slot] = {kInvalidSlot, kInvalidSlot};
    m_targetBuckets.Data()[bucket] = slot;
}
void SceneWorld::UnlinkTarget(uint32_t slot, EntityUUID target) noexcept {
    if (!target.Valid() || m_targetBuckets.IsEmpty()) {
        return;
    }
    TargetLink& link = m_targetLinks.Data()[slot];
    if (link.prev != kInvalidSlot) {
        m_targetLinks.Data()[link.prev].next = link.next;
        if (link.next != kInvalidSlot) {
            m_targetLinks.Data()[link.next].prev = link.prev;
        }
        link = {kInvalidSlot, kInvalidSlot};
        return;
    }
    const uint32_t mask = static_cast<uint32_t>(m_targetBuckets.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashKey(target)) & mask;
    while (m_targetBuckets.Data()[bucket] != kInvalidSlot) {
        if (m_targetBuckets.Data()[bucket] == slot) {
            if (link.next != kInvalidSlot) {
                m_targetLinks.Data()[link.next].prev = kInvalidSlot;
                m_targetBuckets.Data()[bucket] = link.next;
            } else {
                EraseTargetBucket(bucket);
            }
            link = {kInvalidSlot, kInvalidSlot};
            return;
        }
        bucket = (bucket + 1u) & mask;
    }
    link = {kInvalidSlot, kInvalidSlot};
}
void SceneWorld::ClearIncomingTargets(EntityUUID id) noexcept {
    if (!id.Valid() || m_targetBuckets.IsEmpty()) {
        return;
    }
    const uint32_t mask = static_cast<uint32_t>(m_targetBuckets.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashKey(id)) & mask;
    while (m_targetBuckets.Data()[bucket] != kInvalidSlot) {
        const uint32_t head = m_targetBuckets.Data()[bucket];
        if (TargetOfSlot(head) == id) {
            EraseTargetBucket(bucket);
            uint32_t cur = head;
            while (cur != kInvalidSlot) {
                const uint32_t next = m_targetLinks.Data()[cur].next;
                m_targetLinks.Data()[cur] = {kInvalidSlot, kInvalidSlot};
                Attributes* row = m_attributes.Get(m_entities.At(cur));
                if (row) {
                    row->target = {};
                }
                cur = next;
            }
            return;
        }
        bucket = (bucket + 1u) & mask;
    }
}
EntityHandle SceneWorld::Resolve(EntityUUID id) const {
    if (!id.Valid() || m_uuidBuckets.IsEmpty()) {
        return {};
    }
    const uint32_t mask = static_cast<uint32_t>(m_uuidBuckets.Size() - 1u);
    uint32_t bucket = static_cast<uint32_t>(HashKey(id)) & mask;
    for (;;) {
        const uint32_t slot = m_uuidBuckets.Data()[bucket];
        if (slot == kInvalidSlot) {
            return {};
        }
        if (m_ids.Data()[slot] == id) {
            return m_entities.At(slot);
        }
        bucket = (bucket + 1u) & mask;
    }
}
Result<EntityHandle> SceneWorld::Spawn(EntityUUID id, Attributes data, Transform2D local) {
    if (!CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "structural boundary");
    }
    if (!id.Valid() || !Hierarchy::Finite(local)) {
        return scene::Fail(ErrorCode::InvalidArgument, "spawn");
    }
    if (Resolve(id).IsValid()) {
        return scene::Fail(ErrorCode::DuplicateKey, "uuid");
    }
    Result<EntityHandle> created = m_entities.Create();
    if (!created) {
        return created.GetError();
    }
    const EntityHandle h = created.Value();
    Result<void> added = m_attributes.Add(h, data);
    if (!added) {
        (void)m_entities.MarkPendingDestroy(h);
        (void)m_entities.CommitDestroyImmediate(h);
        return added.GetError();
    }
    m_tree.Attach(h);
    (void)m_tree.SetLocal(h, local);
    m_ids.Data()[h.Index()] = id;
    InsertUuid(id, h.Index());
    if (data.target.Valid()) {
        LinkTarget(h.Index(), data.target);
    }
    return h;
}
Result<void> SceneWorld::SetLocal(EntityHandle h, Transform2D local) {
    if (m_committing || (m_stepping && !time.m_inStep)) {
        return scene::Fail(ErrorCode::InvalidState, "transform");
    }
    return m_tree.SetLocal(h, local);
}
Result<void> SceneWorld::SetParent(EntityHandle child, EntityHandle parent) {
    if (!CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "hierarchy");
    }
    return m_tree.SetParent(child, parent);
}
Result<void> SceneWorld::ReparentKeepWorld(EntityHandle child, EntityHandle parent) {
    if (!CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "hierarchy");
    }
    const HierarchyComponent* childNode = m_tree.Get(child);
    if (!childNode || (parent.IsValid() && !m_tree.Get(parent))) {
        return scene::Fail(ErrorCode::InvalidHandle, "parent");
    }
    if (childNode->parent == parent) {
        return {};
    }
    for (EntityHandle h = parent; h.IsValid(); h = m_tree.Get(h)->parent) {
        if (child == h) {
            return scene::Fail(ErrorCode::CyclicDependency, "hierarchy");
        }
    }
    // Validate and refresh atomically first so an overflow leaves m_tree untouched.
    Result<unsigned> fresh = Refresh();
    if (!fresh) {
        return fresh.GetError();
    }
    return m_tree.SetParent(child, parent, true);
}
Result<unsigned> SceneWorld::Refresh() {
    return m_tree.RefreshAtomic(m_candidate.m_nodes, m_entities.HighWaterMark());
}
void SceneWorld::DestroySubtreeInSync(EntityHandle root, Array<EntityUUID>& outDestroyed) noexcept {
    EntityHandle current = root;
    while (m_tree.Get(current)) {
        const HierarchyComponent& node = *m_tree.Get(current);
        if (node.firstChild.IsValid()) {
            current = node.firstChild;
            continue;
        }
        const EntityHandle parent = node.parent;
        m_tree.RemoveLeaf(current);
        const EntityUUID id = Id(current);
        const Attributes* attr = m_attributes.Get(current);
        if (attr && attr->target.Valid()) {
            UnlinkTarget(current.Index(), attr->target);
        }
        EraseUuid(id);
        ClearIncomingTargets(id);
        (void)m_attributes.Remove(current);
        (void)m_entities.MarkPendingDestroy(current);
        (void)m_entities.CommitDestroyImmediate(current);
        m_ids.Data()[current.Index()] = {};
        (void)outDestroyed.TryPushBack(id);
        if (current == root) {
            break;
        }
        current = parent;
    }
}
EntityHandle SceneWorld::SpawnEntityInSync(EntityUUID id, Attributes data, Transform2D local) noexcept {
    Result<EntityHandle> created = m_entities.Create();
    const EntityHandle h = created.Value();
    (void)m_attributes.Add(h, data);
    m_tree.Attach(h);
    (void)m_tree.SetLocal(h, local);
    m_ids.Data()[h.Index()] = id;
    InsertUuid(id, h.Index());
    if (data.target.Valid()) {
        LinkTarget(h.Index(), data.target);
    }
    return h;
}
void SceneWorld::UpdateAttributesInSync(EntityHandle h, const Attributes& desired) noexcept {
    Attributes* row = m_attributes.Get(h);
    if (!row) {
        return;
    }
    row->score = desired.score;
    if (!(row->target == desired.target)) {
        if (row->target.Valid()) {
            UnlinkTarget(h.Index(), row->target);
        }
        row->target = desired.target;
        if (desired.target.Valid()) {
            LinkTarget(h.Index(), desired.target);
        }
    }
}
Result<void> SceneWorld::Enqueue(StructuralCommand command) {
    if (m_stepping && !time.m_inStep) {
        return scene::Fail(ErrorCode::InvalidState, "outside simulation");
    }
    auto queued = m_queue.Push(command);
    if (!queued && time.m_inStep) {
        time.m_failed = time.State().tick;
    }
    return queued;
}
Result<void> SceneWorld::Destroy(EntityRef ref) {
    if (ref.world != Key() || !m_entities.IsAlive(ref.local)) {
        return scene::Fail(ErrorCode::InvalidHandle, "destroy");
    }
    if (m_entities.Pending(ref.local)) {
        return {};
    }
    Result<void> queued = Enqueue({EditKind::Destroy, ref.local, {}});
    if (!queued) {
        return queued;
    }
    return m_entities.MarkPendingDestroy(ref.local);
}
Result<void> SceneWorld::DeferParent(EntityRef child, EntityRef parent) {
    if (child.world != Key() || parent.world != Key() || !m_entities.IsAlive(child.local) ||
        (parent.local.IsValid() && !m_entities.IsAlive(parent.local))) {
        return scene::Fail(ErrorCode::InvalidHandle, "reparent");
    }
    return Enqueue({EditKind::Reparent, child.local, parent.local});
}
Result<void> SceneWorld::Apply(const StructuralCommand& command, Hierarchy& tree, bool dry) {
    if (command.kind == EditKind::Reparent) {
        return tree.SetParent(command.subject, command.parent);
    }
    // An earlier cascade in the same batch may already have removed this child.
    EntityHandle current = command.subject;
    while (tree.Get(current)) {
        const HierarchyComponent& node = *tree.Get(current);
        if (node.firstChild.IsValid()) {
            current = node.firstChild;
            continue;
        }
        const EntityHandle parent = node.parent;
        tree.RemoveLeaf(current);
        if (!dry) {
            const EntityUUID id = Id(current);
            const Attributes* attr = m_attributes.Get(current);
            if (attr && attr->target.Valid()) {
                UnlinkTarget(current.Index(), attr->target);
            }
            EraseUuid(id);
            ClearIncomingTargets(id);
            (void)m_attributes.Remove(current);
            (void)m_entities.MarkPendingDestroy(current);
            (void)m_entities.CommitDestroyImmediate(current);
            m_ids.Data()[current.Index()] = {};
            if (onDestroy) {
                onDestroy.Invoke(id);
            }
        }
        if (current == command.subject) {
            break;
        }
        current = parent;
    }
    return {};
}
Result<void> SceneWorld::Commit() {
    if (m_stepping) {
        return scene::Fail(ErrorCode::InvalidState, "step owns commit");
    }
    return CommitInternal();
}
Result<void> SceneWorld::DiscardPending() {
    if (m_committing || m_stepping) {
        return scene::Fail(ErrorCode::InvalidState, "discard pending");
    }
    const Span<const StructuralCommand> pending = m_queue.Pending();
    for (size_t i = 0; i < pending.Size(); ++i) {
        if (pending[i].kind == EditKind::Destroy) {
            m_entities.ClearPendingDestroy(pending[i].subject);
        }
    }
    m_queue.ClearPending();
    return {};
}
Result<void> SceneWorld::CommitInternal() {
    if (m_committing || m_attributes.Borrowed()) {
        return scene::Fail(ErrorCode::InvalidState, "recursive commit");
    }
    if (m_queue.Pending().IsEmpty()) {
        return {};
    }
    const Span<const StructuralCommand> pending = m_queue.Pending();
    bool hasReparent = false;
    for (size_t i = 0; i < pending.Size(); ++i) {
        if (pending[i].kind == EditKind::Reparent) {
            hasReparent = true;
            break;
        }
    }
    if (hasReparent || m_tree.m_anyDirty) {
        const uint32_t high = m_entities.HighWaterMark();
        if (high > 0u) {
            memcpy(static_cast<void*>(m_candidate.m_nodes.Data()), static_cast<const void*>(m_tree.m_nodes.Data()),
                   static_cast<size_t>(high) * sizeof(HierarchyComponent));
        }
        m_candidate.m_anyDirty = m_tree.m_anyDirty;
        for (size_t i = 0; i < pending.Size(); ++i) {
            Result<void> checked = Apply(pending[i], m_candidate, true);
            if (!checked) {
                return scene::Fail(checked.Code(), "structural command", static_cast<uint32_t>(i));
            }
        }
        // Validate post-batch world transform finiteness before publishing any irreversible destroy.
        Result<unsigned> dryRefresh = m_candidate.RefreshDry(high);
        if (!dryRefresh) {
            return dryRefresh.GetError();
        }
    }
    m_committing = true;
    const Span<const StructuralCommand> batch = m_queue.Freeze();
    for (size_t i = 0; i < batch.Size(); ++i) {
        (void)Apply(batch[i], m_tree, false);
    }
    m_committing = false;
    return {};
}
Result<SnapshotReader> SceneWorld::ReadSnapshot() const {
    if (m_committing) {
        return scene::Fail(ErrorCode::InvalidState, "partial commit");
    }
    Shared<SnapshotPage> page = MakeShared<SnapshotPage>(m_alloc, m_alloc);
    if (!page || !scene::PrepareColumn(page->rows, m_entities.AliveCount())) {
        return scene::Fail(ErrorCode::OutOfMemory, "snapshot");
    }
    for (unsigned i = 0; i < m_entities.HighWaterMark(); ++i) {
        const EntityHandle h = m_entities.At(i);
        if (!h.IsValid()) {
            continue;
        }
        const HierarchyComponent& node = *m_tree.Get(h);
        page->rows.Data()[page->count++] = SnapshotRow{Id(h), Id(node.parent), node.local, *Data(h)};
    }
    SortSnapshotRows(page->rows.Data(), page->count);
    return SnapshotReader(std::move(page));
}
} // namespace nova
