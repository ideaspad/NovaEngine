#include "world.hpp"
#include <atomic>
#include <limits>
#include <math.h>
#include <string.h>

namespace nova {
namespace {
constexpr uint32_t kMaxAutoDeferredCapacity = 4096u;
constexpr uint32_t kMaxSpatialGridBuckets = 32768u;
constexpr uint32_t kMaxSpatialCellsPerEntity = 16u;
constexpr int32_t kMaxSpatialExpandRings = 16;

constexpr uint32_t LowestBit64(uint64_t mask) noexcept {
#if defined(__GNUC__) || defined(__clang__)
    return static_cast<uint32_t>(__builtin_ctzll(mask));
#else
    uint32_t idx = 0u;
    if ((mask & UINT64_C(0x00000000FFFFFFFF)) == 0u) {
        idx += 32u;
        mask >>= 32u;
    }
    if ((mask & UINT64_C(0x000000000000FFFF)) == 0u) {
        idx += 16u;
        mask >>= 16u;
    }
    if ((mask & UINT64_C(0x00000000000000FF)) == 0u) {
        idx += 8u;
        mask >>= 8u;
    }
    if ((mask & UINT64_C(0x000000000000000F)) == 0u) {
        idx += 4u;
        mask >>= 4u;
    }
    if ((mask & UINT64_C(0x0000000000000003)) == 0u) {
        idx += 2u;
        mask >>= 2u;
    }
    if ((mask & UINT64_C(0x0000000000000001)) == 0u) {
        idx += 1u;
    }
    return idx;
#endif
}
[[nodiscard]] uint32_t HashGridCell(int32_t cx, int32_t cy) noexcept {
    const uint32_t ux = static_cast<uint32_t>(cx) * 0x9E3779B1u;
    const uint32_t uy = static_cast<uint32_t>(cy) * 0x85EBCA77u;
    uint32_t h = ux ^ (uy + 0xC2B2AE3Du + (ux << 6u) + (ux >> 2u));
    h ^= h >> 16u;
    h *= 0x7FEB352Du;
    h ^= h >> 15u;
    return h;
}
uint32_t ComputeSpatialGridBucketCount(uint32_t capacity) noexcept {
    uint32_t buckets = 1024u;
    while (buckets < capacity && buckets < kMaxSpatialGridBuckets) {
        buckets <<= 1u;
    }
    return buckets;
}
[[nodiscard]] bool IsValidBoundsMode(SpatialBoundsMode mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(SpatialBoundsMode::EntityBounds);
}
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
struct WorldAabb2D {
    double minX = 0.0;
    double minY = 0.0;
    double maxX = 0.0;
    double maxY = 0.0;
};
[[nodiscard]] bool IsCanonicalEntityBefore(EntityUUID idA, EntityHandle a, EntityUUID idB, EntityHandle b) noexcept {
    if (!(idA == idB)) {
        return idA.Before(idB);
    }
    if (a.Index() != b.Index()) {
        return a.Index() < b.Index();
    }
    return a.raw < b.raw;
}
[[nodiscard]] bool IsCanonicalEntityBefore(const SceneWorld& world, EntityHandle a, EntityHandle b) noexcept {
    return IsCanonicalEntityBefore(world.Id(a), a, world.Id(b), b);
}
void SiftDownEntityMaxHeap(const SceneWorld& world, EntityHandle* handles, uint32_t start, uint32_t end) noexcept {
    uint32_t root = start;
    while (root * 2u + 1u < end) {
        const uint32_t child = root * 2u + 1u;
        uint32_t largest = root;
        if (IsCanonicalEntityBefore(world, handles[largest], handles[child])) {
            largest = child;
        }
        if (child + 1u < end && IsCanonicalEntityBefore(world, handles[largest], handles[child + 1u])) {
            largest = child + 1u;
        }
        if (largest == root) {
            return;
        }
        const EntityHandle tmp = handles[root];
        handles[root] = handles[largest];
        handles[largest] = tmp;
        root = largest;
    }
}
void BuildEntityMaxHeap(const SceneWorld& world, EntityHandle* handles, uint32_t count) noexcept {
    if (count < 2u) {
        return;
    }
    for (uint32_t start = count / 2u; start > 0u; --start) {
        SiftDownEntityMaxHeap(world, handles, start - 1u, count);
    }
}
void SortEntityHandlesAscending(const SceneWorld& world, EntityHandle* handles, uint32_t count,
                                bool alreadyMaxHeap) noexcept {
    if (count < 2u) {
        return;
    }
    if (!alreadyMaxHeap) {
        BuildEntityMaxHeap(world, handles, count);
    }
    for (uint32_t end = count - 1u; end > 0u; --end) {
        const EntityHandle tmp = handles[end];
        handles[end] = handles[0];
        handles[0] = tmp;
        SiftDownEntityMaxHeap(world, handles, 0u, end);
    }
}
void CollectCanonicalBounded(const SceneWorld& world, EntityHandle candidate, Span<EntityHandle> outHandles,
                             uint32_t outCap, uint32_t& written, uint32_t& totalMatched, bool& heapBuilt) noexcept {
    ++totalMatched;
    if (outCap == 0u) {
        return;
    }
    if (written < outCap) {
        outHandles[written++] = candidate;
        return;
    }
    if (!heapBuilt) {
        BuildEntityMaxHeap(world, outHandles.Data(), outCap);
        heapBuilt = true;
    }
    if (IsCanonicalEntityBefore(world, candidate, outHandles[0])) {
        outHandles[0] = candidate;
        SiftDownEntityMaxHeap(world, outHandles.Data(), 0u, outCap);
    }
}
[[nodiscard]] bool ResolveEntityWorldMatrix(const Hierarchy& tree, const HierarchyComponent& node,
                                            Transform2D& outMatrix) noexcept {
    if (!node.dirty) {
        outMatrix = node.worldMatrix;
        return Hierarchy::Finite(outMatrix);
    }
    if (!Hierarchy::Finite(node.local)) {
        return false;
    }
    // Collect dirty ancestors and compose strictly top-down (left-associative),
    // matching Hierarchy::Refresh() bit-for-bit with 0-ULP drift and zero heap allocation.
    constexpr uint32_t kStackDepth = 64u;
    const HierarchyComponent* chain[kStackDepth]{};
    uint32_t count = 0u;
    const HierarchyComponent* curNode = &node;
    Transform2D base = Transform2D::Identity();
    bool hasBase = false;
    bool overflowedStack = false;
    uint32_t totalDirtyDepth = 0u;
    while (curNode != nullptr) {
        if (!curNode->dirty) {
            base = curNode->worldMatrix;
            if (!Hierarchy::Finite(base)) {
                return false;
            }
            hasBase = true;
            break;
        }
        if (count < kStackDepth) {
            chain[count++] = curNode;
        } else {
            overflowedStack = true;
        }
        ++totalDirtyDepth;
        if (totalDirtyDepth > kWorldEntityCapacityLimit) {
            return false;
        }
        curNode = curNode->parent.IsValid() ? tree.Get(curNode->parent) : nullptr;
    }
    if (!overflowedStack) {
        Transform2D composed = hasBase ? base : chain[count - 1u]->local;
        const uint32_t startIdx = hasBase ? count : (count - 1u);
        if (!Hierarchy::Finite(composed)) {
            return false;
        }
        for (uint32_t idx = startIdx; idx > 0u; --idx) {
            composed = composed.Compose(chain[idx - 1u]->local);
            if (!Hierarchy::Finite(composed)) {
                return false;
            }
        }
        outMatrix = composed;
        return true;
    }
    Transform2D composed = hasBase ? base : Transform2D::Identity();
    bool initialized = hasBase;
    uint32_t remaining = totalDirtyDepth;
    while (remaining > 0u) {
        const uint32_t chunk = remaining > kStackDepth ? kStackDepth : remaining;
        const uint32_t skip = remaining - chunk;
        const HierarchyComponent* walk = &node;
        for (uint32_t s = 0u; s < skip; ++s) {
            walk = tree.Get(walk->parent);
            if (!walk) {
                return false;
            }
        }
        for (uint32_t c = 0u; c < chunk; ++c) {
            if (!walk) {
                return false;
            }
            chain[c] = walk;
            walk = walk->parent.IsValid() ? tree.Get(walk->parent) : nullptr;
        }
        for (uint32_t idx = chunk; idx > 0u; --idx) {
            if (!initialized) {
                composed = chain[idx - 1u]->local;
                initialized = true;
            } else {
                composed = composed.Compose(chain[idx - 1u]->local);
            }
            if (!Hierarchy::Finite(composed)) {
                return false;
            }
        }
        remaining -= chunk;
    }
    outMatrix = composed;
    return true;
}
[[nodiscard]] bool ComputeEntityWorldAabb(const SceneWorld& world, EntityHandle h, const Transform2D& worldMatrix,
                                          bool useBounds, WorldAabb2D& outBox, bool* outHasExtent = nullptr) noexcept {
    const double wx = static_cast<double>(worldMatrix.m02);
    const double wy = static_cast<double>(worldMatrix.m12);
    if (!useBounds) {
        if (outHasExtent != nullptr) {
            *outHasExtent = false;
        }
        outBox = {wx, wy, wx, wy};
        return true;
    }
    double localCenterX = 0.0;
    double localCenterY = 0.0;
    double localHalfX = 0.0;
    double localHalfY = 0.0;
    bool hasExtent = false;
    if (const EntityPropsComponent* props = world.GetEntityProps(h)) {
        if (IsFiniteFloat(props->width) && IsFiniteFloat(props->height) && props->width > 0.0f &&
            props->height > 0.0f) {
            localHalfX = 0.5 * static_cast<double>(props->width);
            localHalfY = 0.5 * static_cast<double>(props->height);
            hasExtent = true;
        }
    }
    if (!hasExtent) {
        if (const Sprite2DComponent* sprite = world.GetSprite2D(h)) {
            if (sprite->size.IsFinite() && sprite->pivot.IsFinite() && sprite->size.x > 0.0f &&
                sprite->size.y > 0.0f) {
                const double sizeX = static_cast<double>(sprite->size.x);
                const double sizeY = static_cast<double>(sprite->size.y);
                const double pivotX = static_cast<double>(sprite->pivot.x);
                const double pivotY = static_cast<double>(sprite->pivot.y);
                const double localMinX = -pivotX * sizeX;
                const double localMaxX = (1.0 - pivotX) * sizeX;
                const double localMinY = -pivotY * sizeY;
                const double localMaxY = (1.0 - pivotY) * sizeY;
                localCenterX = 0.5 * (localMinX + localMaxX);
                localCenterY = 0.5 * (localMinY + localMaxY);
                localHalfX = 0.5 * (localMaxX - localMinX);
                localHalfY = 0.5 * (localMaxY - localMinY);
                hasExtent = true;
            }
        }
    }
    if (outHasExtent != nullptr) {
        *outHasExtent = hasExtent;
    }
    if (!hasExtent) {
        outBox = {wx, wy, wx, wy};
        return true;
    }
    const double m00 = static_cast<double>(worldMatrix.m00);
    const double m01 = static_cast<double>(worldMatrix.m01);
    const double m10 = static_cast<double>(worldMatrix.m10);
    const double m11 = static_cast<double>(worldMatrix.m11);
    const double cx = m00 * localCenterX + m01 * localCenterY + wx;
    const double cy = m10 * localCenterX + m11 * localCenterY + wy;
    const double hx = fabs(m00) * localHalfX + fabs(m01) * localHalfY;
    const double hy = fabs(m10) * localHalfX + fabs(m11) * localHalfY;
    const double minX = cx - hx;
    const double maxX = cx + hx;
    const double minY = cy - hy;
    const double maxY = cy + hy;
    if (!isfinite(minX) || !isfinite(maxX) || !isfinite(minY) || !isfinite(maxY)) {
        return false;
    }
    outBox = {minX, minY, maxX, maxY};
    return true;
}
[[nodiscard]] bool PassesSpatialFilter(const SceneWorld& world, EntityHandle h,
                                       const SpatialQueryFilter& filter) noexcept {
    if (filter.exclude.IsValid() && h == filter.exclude) {
        return false;
    }
    if (filter.layerMask == 0u) {
        return false;
    }
    const MetaComponent* meta = world.GetMeta(h);
    const uint32_t entityLayerMask = meta ? meta->layerMask : 1u;
    const uint32_t entityFlags = meta ? meta->flags : 0u;
    const bool entityActive = meta ? meta->active : true;
    if (filter.activeOnly && !entityActive) {
        return false;
    }
    if ((entityLayerMask & filter.layerMask) == 0u) {
        return false;
    }
    if (filter.tagMask != 0u && (entityFlags & filter.tagMask) == 0u) {
        return false;
    }
    if (filter.requiredTag.IsValid() && (!meta || !(meta->tag == filter.requiredTag))) {
        return false;
    }
    return true;
}
[[nodiscard]] double PointToAabbDistanceSquared(double px, double py, const WorldAabb2D& box) noexcept {
    const double clampedX = px < box.minX ? box.minX : (px > box.maxX ? box.maxX : px);
    const double clampedY = py < box.minY ? box.minY : (py > box.maxY ? box.maxY : py);
    const double dx = clampedX - px;
    const double dy = clampedY - py;
    return dx * dx + dy * dy;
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
            m_slots[i].ClearWorldTickets();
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
    if (!slot->instance->CanRetire()) {
        return scene::Fail(ErrorCode::InvalidState, "world in use");
    }
    // Invalidate before releasing any callbacks. Generation 2^48 is a permanently retired slot.
    ++slot->generation;
    slot->pending = {};
    slot->ClearWorldTickets();
    Unique<SceneWorld> retired = std::move(slot->instance);
    return {};
}
Result<WorldKey> WorldManager::NextReplacementKey(WorldKey current) const {
    const Slot* slot = MatchConst(current);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "world");
    }
    if (!slot->instance->CanRetire()) {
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
    if (!slot->instance->CanRetire()) {
        return scene::Fail(ErrorCode::InvalidState, "replace barrier");
    }
    if (!candidate || !candidate->CanRetire() || !candidate->Entities().Capacity()) {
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
    slot->ClearWorldTickets();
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
    for (uint32_t i = 0; i < kMaxWorldTicketsPerSlot; ++i) {
        if (slot->pendingWorlds[i].request == 0u) {
            const uint64_t req = ++m_request;
            slot->pendingWorlds[i] = {req, version};
            return WorldTicket{m_session, world, req, version};
        }
    }
    return scene::Fail(ErrorCode::OutOfCapacity, "world tickets");
}
Result<void> WorldManager::ValidateWorldTicket(const WorldTicket& ticket) const {
    if (ticket.session != m_session) {
        return scene::Fail(ErrorCode::CrossContext, "session");
    }
    const Slot* slot = MatchConst(ticket.world);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "old world");
    }
    if (!ticket.request) {
        return scene::Fail(ErrorCode::StaleLease, "request or version");
    }
    bool found = false;
    for (uint32_t i = 0; i < kMaxWorldTicketsPerSlot; ++i) {
        const PendingWorldTicket& expected = slot->pendingWorlds[i];
        if (expected.request == ticket.request) {
            if (expected.version == ticket.version) {
                found = true;
            }
            break;
        }
    }
    if (!found) {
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
    for (uint32_t i = 0; i < kMaxWorldTicketsPerSlot; ++i) {
        if (slot->pendingWorlds[i].request == ticket.request) {
            slot->pendingWorlds[i] = {};
            break;
        }
    }
    return {};
}
Result<void> WorldManager::CancelWorldTicket(const WorldTicket& ticket) {
    if (ticket.session != m_session) {
        return scene::Fail(ErrorCode::CrossContext, "session");
    }
    Slot* slot = Match(ticket.world);
    if (!slot) {
        return scene::Fail(ErrorCode::InvalidHandle, "old world");
    }
    if (!ticket.request) {
        return scene::Fail(ErrorCode::StaleLease, "request or version");
    }
    for (uint32_t i = 0; i < kMaxWorldTicketsPerSlot; ++i) {
        if (slot->pendingWorlds[i].request == ticket.request && slot->pendingWorlds[i].version == ticket.version) {
            slot->pendingWorlds[i] = {};
            return {};
        }
    }
    return scene::Fail(ErrorCode::StaleLease, "request or version");
}
uint32_t WorldManager::ActiveWorldTicketCount(WorldKey world) const noexcept {
    const Slot* slot = MatchConst(world);
    if (!slot) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t i = 0; i < kMaxWorldTicketsPerSlot; ++i) {
        if (slot->pendingWorlds[i].request != 0u) {
            ++count;
        }
    }
    return count;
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
Result<void> DeferredQueue::Reserve(AllocatorContext allocator, uint32_t pageCapacity) {
    if (pageCapacity <= kInlineCapacity) {
        return {};
    }
    if (m_size[0] || m_size[1] || !allocator.IsValid() || pageCapacity > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidArgument, "deferred capacity");
    }
    Array<StructuralCommand> storage(allocator);
    if (!scene::PrepareColumn(storage, pageCapacity * 2u)) {
        return scene::Fail(ErrorCode::OutOfMemory, "commands");
    }
    m_dynamic = std::move(storage);
    m_limit = pageCapacity;
    return {};
}
Result<void> DeferredQueue::Push(StructuralCommand command) {
    if (m_size[m_write] == m_limit) {
        return scene::Fail(ErrorCode::OutOfCapacity, "commands");
    }
    if (m_next == UINT64_MAX) {
        return scene::Fail(ErrorCode::Overflow, "sequence");
    }
    command.sequence = ++m_next;
    PageData(m_write)[m_size[m_write]++] = command;
    return {};
}
Span<const StructuralCommand> DeferredQueue::Freeze() {
    const Span<const StructuralCommand> batch = Pending();
    m_write = 1 - m_write;
    m_size[m_write] = 0;
    return batch;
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
        m_tree.m_dirtyRoots.Reset();
        m_candidate.m_nodes.Reset();
        m_uuidBuckets.Reset();
        m_targetLinks.Reset();
        m_targetBuckets.Reset();
        m_queue.ResetDynamic();
        m_spatialGrid.storage.Reset();
        m_spatialGrid.capacity = 0u;
        m_spatialGrid.bucketCount = 0u;
        m_spatialGrid.entryCap = 0u;
        m_spatialGrid.entryCount = 0u;
        m_spatialGrid.largeCount = 0u;
        m_spatialGrid.stamp = 0u;
        m_spatialGrid.built = false;
        m_spatialGrid.dirty = true;
    };
    const uint32_t buckets = ComputeBucketCount(m_capacity);
    m_tree.m_nodes = Array<HierarchyComponent>(m_alloc);
    m_tree.m_dirtyRoots = Array<uint32_t>(m_alloc);
    m_candidate.m_nodes = Array<HierarchyComponent>(m_alloc);
    if (!scene::PrepareColumn(m_ids, m_capacity) || !scene::PrepareColumn(m_tree.m_nodes, m_capacity) ||
        !m_tree.m_dirtyRoots.Reserve(m_capacity) || !scene::PrepareColumn(m_candidate.m_nodes, m_capacity) ||
        !scene::PrepareColumn(m_uuidBuckets, buckets, kInvalidSlot) ||
        !scene::PrepareColumn(m_targetLinks, m_capacity) ||
        !scene::PrepareColumn(m_targetBuckets, buckets, kInvalidSlot)) {
        resetPartial();
        return scene::Fail(ErrorCode::OutOfMemory, "world columns");
    }
    if (m_capacity > kSpatialGridThreshold) {
        const uint32_t gridBuckets = ComputeSpatialGridBucketCount(m_capacity);
        const uint32_t gridEntries = m_capacity * 4u;
        const uint32_t totalWords = gridBuckets + gridEntries * 2u + m_capacity * 2u;
        if (!scene::PrepareColumn(m_spatialGrid.storage, totalWords, 0u)) {
            resetPartial();
            return scene::Fail(ErrorCode::OutOfMemory, "spatial grid");
        }
        m_spatialGrid.capacity = m_capacity;
        m_spatialGrid.bucketCount = gridBuckets;
        m_spatialGrid.entryCap = gridEntries;
        m_spatialGrid.built = false;
        m_spatialGrid.dirty = true;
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
    return m_attributes.Reserve(m_capacity);
}
Result<void> SceneWorld::Reserve2DComponents(uint32_t capacity) {
    if (!m_entities.Capacity()) {
        return scene::Fail(ErrorCode::InvalidState, "uninitialized world");
    }
    const uint32_t targetCap = capacity ? capacity : m_capacity;
    if (targetCap > kWorldEntityCapacityLimit) {
        return scene::Fail(ErrorCode::InvalidArgument, "component pool capacity");
    }
    if (!m_meta.Capacity()) {
        Result<void> r = m_meta.Reserve(targetCap);
        if (!r) {
            return r;
        }
    }
    if (!m_prevTransforms.Capacity()) {
        Result<void> r = m_prevTransforms.Reserve(targetCap);
        if (!r) {
            return r;
        }
    }
    if (!m_sprites.Capacity()) {
        Result<void> r = m_sprites.Reserve(targetCap);
        if (!r) {
            return r;
        }
    }
    if (!m_props.Capacity()) {
        Result<void> r = m_props.Reserve(targetCap);
        if (!r) {
            return r;
        }
    }
    return {};
}
bool SceneWorld::AnyPoolBorrowed() const noexcept {
    return m_attributes.Borrowed() || m_meta.Borrowed() || m_prevTransforms.Borrowed() || m_sprites.Borrowed() ||
           m_props.Borrowed();
}
bool SceneWorld::CanReplace() const {
    return !m_committing && !m_stepping && !AnyPoolBorrowed();
}
Result<void> SceneWorld::CaptureStep(scene::StepCheckpoint& checkpoint,
                                     Array<scene::StepEntityState>& rows) const noexcept {
    if (!CanRetire() || !Pending().IsEmpty() || m_tree.m_anyDirty || onDestroy || !m_entities.Capacity()) {
        return scene::Fail(ErrorCode::InvalidState, "scene checkpoint boundary");
    }
    const uint32_t high = m_entities.HighWaterMark();
    if (rows.Capacity() < high) {
        return scene::Fail(ErrorCode::OutOfCapacity, "scene checkpoint");
    }
    if (m_stepCapture == UINT64_MAX) {
        return scene::Fail(ErrorCode::Overflow, "scene checkpoint sequence exhausted");
    }
    // A reconstructed world can share its address, key and scratch with a
    // retired one. Lease disjoint capture ranges across world lifetimes.
    // Only the first capture and each range boundary touch a shared atomic.
    constexpr uint64_t range = UINT64_C(1) << 20;
    uint64_t nextCapture = m_stepCapture + 1u;
    if (!m_stepCapture || !(nextCapture & (range - 1u))) {
        static std::atomic<uint64_t> lastBase{0};
        auto base = lastBase.load(std::memory_order_relaxed);
        do {
            if (base > UINT64_MAX - range) {
                return scene::Fail(ErrorCode::Overflow, "scene checkpoint ranges exhausted");
            }
            nextCapture = base + range;
        } while (!lastBase.compare_exchange_weak(base, nextCapture, std::memory_order_relaxed));
    }
    // Keep constructed scratch between steps. Only touched slots and live
    // component rows are copied, not spare capacity or derived world matrices.
    while (rows.Size() < high) {
        if (!rows.TryPushBack(scene::StepEntityState{})) {
            return scene::Fail(ErrorCode::OutOfCapacity, "scene checkpoint");
        }
    }
    auto* data = rows.Data();
    auto indexOf = [](EntityHandle h) -> uint16_t {
        return h.IsValid() ? static_cast<uint16_t>(h.Index()) : UINT16_MAX;
    };
    for (uint32_t i = 0; i < high; ++i) {
        auto& row = data[i];
        const auto& slot = m_entities.AtSlot(i);
        row.generation = slot.generation;
        row.tag = slot.tag;
        row.retired = slot.retired;
        if (!slot.tag) {
            continue;
        }
        const auto& node = m_tree.m_nodes.Data()[i];
        row.id = m_ids.Data()[i];
        row.local = node.local;
        row.depth = node.depth;
        row.parent = indexOf(node.parent);
        row.firstChild = indexOf(node.firstChild);
        row.prevSibling = indexOf(node.prevSibling);
        row.nextSibling = indexOf(node.nextSibling);
    }
    using Row = scene::StepEntityState;
    auto capture = [data](const auto& pool, auto slot, auto store) {
        const auto count = static_cast<uint32_t>(pool.Size());
        for (uint32_t i = 0; i < count; ++i) {
            data[i].*slot = static_cast<uint16_t>(pool.m_handles.Data()[i].Index());
            store(data[i], pool.m_data.Data()[i]);
        }
        return count;
    };
    checkpoint.attributes = capture(m_attributes, &Row::attributeSlot, [](Row& row, const Attributes& v) {
        row.score = v.score;
        row.target = v.target;
    });
    checkpoint.metas = capture(m_meta, &Row::metaSlot, [](Row& row, const auto& v) { row.meta = v; });
    checkpoint.previous = capture(m_prevTransforms, &Row::prevSlot, [](Row& row, const auto& v) { row.prev = v; });
    checkpoint.sprites = capture(m_sprites, &Row::spriteSlot, [](Row& row, const auto& v) { row.sprite = v; });
    checkpoint.props = capture(m_props, &Row::propsSlot, [](Row& row, const auto& v) { row.props = v; });
    if (high) {
        data[0].sourceWorld = this;
    }
    checkpoint.owner = this;
    checkpoint.rows = data;
    checkpoint.key = Key();
    m_stepCapture = nextCapture;
    checkpoint.capture = nextCapture;
    m_stepRestorable = true;
    checkpoint.nextCommand = m_queue.m_next;
    checkpoint.high = high;
    return {};
}

Result<void> SceneWorld::RestoreStep(scene::StepCheckpoint& checkpoint,
                                     const Array<scene::StepEntityState>& rows) noexcept {
    if (!m_stepRestorable || checkpoint.capture != m_stepCapture || checkpoint.owner != this ||
        checkpoint.key != Key() || checkpoint.rows != rows.Data() || checkpoint.high > rows.Size() ||
        (checkpoint.high && rows.Data()[0].sourceWorld != this) || !CanRetire() || onDestroy) {
        return scene::Fail(ErrorCode::InvalidState, "scene checkpoint mismatch");
    }
    // Consume once on the world before the first write. Clearing only the
    // caller's copy would leave aliases able to undo later successful steps.
    m_stepRestorable = false;
    checkpoint.owner = nullptr;
    m_queue.ClearPending();
    m_queue.m_next = checkpoint.nextCommand;
    const auto* data = rows.Data();
    const uint32_t high = checkpoint.high;
    auto& registry = m_entities;
    const uint32_t candidateHigh = registry.m_high;
    registry.m_alive = 0;
    registry.m_retired = 0;
    registry.m_high = high;
    registry.InitAvailableBits(registry.Capacity());
    for (uint32_t i = 0; i < m_uuidBuckets.Size(); ++i) {
        m_uuidBuckets.Data()[i] = kInvalidSlot;
        m_targetBuckets.Data()[i] = kInvalidSlot;
    }
    for (uint32_t i = 0; i < candidateHigh; ++i) {
        auto& slot = registry.AtSlot(i);
        slot = {};
        m_targetLinks.Data()[i] = {};
        m_ids.Data()[i] = {};
        m_tree.m_nodes.Data()[i] = {};
        if (i >= high) {
            continue;
        }
        const auto& row = data[i];
        slot.generation = row.generation;
        slot.tag = row.tag;
        slot.retired = row.retired;
        if (!slot.tag && !slot.retired) {
            continue;
        }
        const uint32_t word = i / 64u;
        uint64_t& leaf = registry.LeafWord(word);
        leaf &= ~(UINT64_C(1) << (i % 64u));
        if (!leaf) {
            uint64_t& summary = registry.m_availSummary[word / 64u];
            summary &= ~(UINT64_C(1) << (word % 64u));
            if (!summary) {
                registry.m_availRoot &= ~(UINT64_C(1) << (word / 64u));
            }
        }
        if (slot.retired) {
            ++registry.m_retired;
            continue;
        }
        ++registry.m_alive;
        m_ids.Data()[i] = row.id;
        InsertUuid(row.id, i);
    }
    m_tree.m_dirtyRoots.Clear();
    m_tree.m_dirtyRootsFull = true;
    m_tree.m_anyDirty = true;
    for (uint32_t i = 0; i < high; ++i) {
        const auto& row = data[i];
        if (!row.tag) {
            continue;
        }
        auto& node = m_tree.m_nodes.Data()[i];
        node.self = registry.At(i);
        node.parent = registry.At(row.parent);
        node.firstChild = registry.At(row.firstChild);
        node.prevSibling = registry.At(row.prevSibling);
        node.nextSibling = registry.At(row.nextSibling);
        node.depth = row.depth;
        node.local = row.local;
        node.dirty = true;
    }
    using Row = scene::StepEntityState;
    auto restore = [&](auto& pool, uint32_t count, auto slot, auto value) {
        // Scene-owned pools have no external unbind hooks. Clear sparse
        // entries for all candidate rows before replaying the saved ordering.
        for (size_t i = 0; i < pool.Size(); ++i) {
            pool.m_sparse.Data()[pool.m_handles.Data()[i].Index()] = pool.kInvalidRow;
        }
        pool.m_handles.Clear();
        pool.m_data.Clear();
        for (uint32_t i = 0; i < count; ++i) {
            const auto h = registry.At(data[i].*slot);
            if (!pool.Add(h, value(data[i]))) {
                return false;
            }
        }
        return true;
    };
    if (!restore(m_attributes, checkpoint.attributes, &Row::attributeSlot,
                 [](const Row& row) { return Attributes{row.score, row.target}; }) ||
        !restore(m_meta, checkpoint.metas, &Row::metaSlot, [](const Row& row) -> const auto& { return row.meta; }) ||
        !restore(m_prevTransforms, checkpoint.previous, &Row::prevSlot,
                 [](const Row& row) -> const auto& { return row.prev; }) ||
        !restore(m_sprites, checkpoint.sprites, &Row::spriteSlot,
                 [](const Row& row) -> const auto& { return row.sprite; }) ||
        !restore(m_props, checkpoint.props, &Row::propsSlot, [](const Row& row) -> const auto& { return row.props; })) {
        return scene::Fail(ErrorCode::InvalidState, "scene checkpoint restore");
    }
    for (uint32_t i = 0; i < checkpoint.attributes; ++i) {
        LinkTarget(data[i].attributeSlot, data[i].target);
    }
    m_spatialGrid.built = false;
    InvalidateSpatialGrid();
    Result<unsigned> refreshed = Refresh();
    if (!refreshed) {
        return refreshed.GetError();
    }
    return {};
}
void SceneWorld::RetireEntityComponents(EntityHandle h) noexcept {
    if (m_meta.Has(h)) {
        (void)m_meta.Remove(h);
    }
    if (m_prevTransforms.Has(h)) {
        (void)m_prevTransforms.Remove(h);
    }
    if (m_sprites.Has(h)) {
        (void)m_sprites.Remove(h);
    }
    if (m_props.Has(h)) {
        (void)m_props.Remove(h);
    }
}
namespace {
template <class T>
Result<void> SetOptionalComponent(ComponentPool<T>& pool, const EntityRegistry& entities, uint32_t worldCapacity,
                                  EntityHandle h, const T& value) {
    if (!entities.IsAlive(h)) {
        return scene::Fail(ErrorCode::InvalidHandle, "component");
    }
    if (T* existing = pool.Get(h)) {
        *existing = value;
        return {};
    }
    if (!pool.Capacity()) {
        Result<void> res = pool.Reserve(worldCapacity);
        if (!res) {
            return res;
        }
    }
    return pool.Add(h, value);
}
template <class T>
Result<void> RemoveOptionalComponent(ComponentPool<T>& pool, const EntityRegistry& entities, EntityHandle h) {
    if (!entities.IsAlive(h)) {
        return scene::Fail(ErrorCode::InvalidHandle, "component");
    }
    if (!pool.Capacity()) {
        return scene::Fail(ErrorCode::NotFound, "component");
    }
    return pool.Remove(h);
}
} // namespace
Result<void> SceneWorld::SetMeta(EntityHandle h, const MetaComponent& value) {
    return SetOptionalComponent(m_meta, m_entities, m_capacity, h, value);
}
Result<void> SceneWorld::RemoveMeta(EntityHandle h) {
    return RemoveOptionalComponent(m_meta, m_entities, h);
}
Result<void> SceneWorld::SetPrevTransform2D(EntityHandle h, const PrevTransform2DComponent& value) {
    return SetOptionalComponent(m_prevTransforms, m_entities, m_capacity, h, value);
}
Result<void> SceneWorld::RemovePrevTransform2D(EntityHandle h) {
    return RemoveOptionalComponent(m_prevTransforms, m_entities, h);
}
Result<void> SceneWorld::SetSprite2D(EntityHandle h, const Sprite2DComponent& value) {
    Result<void> res = SetOptionalComponent(m_sprites, m_entities, m_capacity, h, value);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
}
Result<void> SceneWorld::RemoveSprite2D(EntityHandle h) {
    Result<void> res = RemoveOptionalComponent(m_sprites, m_entities, h);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
}
Result<void> SceneWorld::SetEntityProps(EntityHandle h, const EntityPropsComponent& value) {
    Result<void> res = SetOptionalComponent(m_props, m_entities, m_capacity, h, value);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
}
Result<void> SceneWorld::RemoveEntityProps(EntityHandle h) {
    Result<void> res = RemoveOptionalComponent(m_props, m_entities, h);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
}
Result<void> SceneWorld::CapturePrevTransforms() {
    if (!m_entities.Capacity()) {
        return scene::Fail(ErrorCode::InvalidState, "uninitialized world");
    }
    // Do not publish a partial previous frame on a full pool or deferred edit.
    if (m_prevTransforms.Borrowed()) {
        return scene::Fail(ErrorCode::InvalidState, "previous transform borrow");
    }
    if (m_prevTransforms.Capacity() && m_entities.AliveCount() > m_prevTransforms.Capacity()) {
        return scene::Fail(ErrorCode::OutOfCapacity, "previous transforms");
    }
    if (!m_prevTransforms.Capacity() && m_entities.AliveCount() > 0u) {
        Result<void> res = m_prevTransforms.Reserve(m_capacity);
        if (!res) {
            return res;
        }
    }
    const uint32_t high = m_entities.HighWaterMark();
    for (uint32_t i = 0u; i < high; ++i) {
        const EntityHandle h = m_entities.At(i);
        if (!h.IsValid()) {
            continue;
        }
        const HierarchyComponent* node = m_tree.Get(h);
        if (!node) {
            continue;
        }
        PrevTransform2DComponent prev{};
        prev.local = node->local;
        prev.worldMatrix = node->worldMatrix;
        prev.position = {node->worldMatrix.m02, node->worldMatrix.m12};
        if (const EntityPropsComponent* props = m_props.Get(h)) {
            prev.rotation = props->rotation;
        }
        prev.valid = true;
        Result<void> st = SetPrevTransform2D(h, prev);
        if (!st) {
            return st;
        }
    }
    return {};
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
    InvalidateSpatialGrid();
    return h;
}
Result<void> SceneWorld::SetLocal(EntityHandle h, Transform2D local) {
    if (m_committing || (m_stepping && !m_inStep)) {
        return scene::Fail(ErrorCode::InvalidState, "transform");
    }
    Result<void> res = m_tree.SetLocal(h, local);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
}
Result<void> SceneWorld::SetParent(EntityHandle child, EntityHandle parent) {
    if (!CanReplace()) {
        return scene::Fail(ErrorCode::InvalidState, "hierarchy");
    }
    Result<void> res = m_tree.SetParent(child, parent);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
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
    Result<void> res = m_tree.SetParent(child, parent, true);
    if (res) {
        InvalidateSpatialGrid();
    }
    return res;
}
Result<unsigned> SceneWorld::Refresh() {
    Result<unsigned> res = m_tree.RefreshAtomic(m_candidate.m_nodes, m_entities.HighWaterMark());
    if (res && res.Value() > 0u) {
        InvalidateSpatialGrid();
    }
    return res;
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
        RetireEntityComponents(current);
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
    InvalidateSpatialGrid();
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
    InvalidateSpatialGrid();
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
    if (m_stepping && !m_inStep) {
        return scene::Fail(ErrorCode::InvalidState, "outside simulation");
    }
    auto queued = m_queue.Push(command);
    if (!queued && m_inStep) {
        m_stepQueueFailed = true;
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
            RetireEntityComponents(current);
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
    if (m_committing || m_dispatchingDestroy || AnyPoolBorrowed()) {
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
        m_candidate.m_dirtyRootsFull = true;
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
    InvalidateSpatialGrid();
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
void SceneWorld::RevertSpawnedEntities(Span<const EntityHandle> spawned,
                                       const scene::SpawnRollbackMark& mark) noexcept {
    for (size_t idx = spawned.Size(); idx > 0u; --idx) {
        const EntityHandle h = spawned[idx - 1u];
        if (!m_entities.IsAlive(h)) {
            continue;
        }
        if (const HierarchyComponent* node = m_tree.Get(h)) {
            while (node->firstChild.IsValid()) {
                m_tree.Detach(node->firstChild);
            }
            m_tree.RemoveLeaf(h);
        }
        const EntityUUID id = Id(h);
        const Attributes* attr = m_attributes.Get(h);
        if (attr && attr->target.Valid()) {
            UnlinkTarget(h.Index(), attr->target);
        }
        EraseUuid(id);
        RetireEntityComponents(h);
        (void)m_attributes.Remove(h);
        m_ids.Data()[h.Index()] = {};
        m_entities.RevertCreate(h);
    }
    m_entities.RestoreHighWaterMark(mark.highWater);
    while (m_tree.m_dirtyRoots.Size() > mark.dirtyRootsSize) {
        m_tree.m_dirtyRoots.PopBack();
    }
    m_tree.m_dirtyRootsFull = mark.dirtyRootsFull;
    m_tree.m_anyDirty = mark.anyDirty;
    InvalidateSpatialGrid();
}
uint64_t SceneWorld::OccupiedSlotWord(uint32_t wordIdx, uint32_t high) const noexcept {
    const uint32_t base = wordIdx * 64u;
    if (base >= high) {
        return 0u;
    }
    const uint64_t avail = wordIdx < EntityRegistry::kInlineAvailWords
                               ? m_entities.m_availInline[wordIdx]
                               : m_entities.m_availExtra.Data()[wordIdx - EntityRegistry::kInlineAvailWords];
    const uint32_t rem = high - base;
    const uint64_t validMask = rem >= 64u ? ~UINT64_C(0) : ((UINT64_C(1) << rem) - UINT64_C(1));
    return (~avail) & validMask;
}
bool SceneWorld::TryResolveEntityWorldMatrix(EntityHandle h, Transform2D& outMatrix) const noexcept {
    if (!m_entities.IsAlive(h)) {
        return false;
    }
    const HierarchyComponent* node = m_tree.Get(h);
    if (!node) {
        return false;
    }
    return ResolveEntityWorldMatrix(m_tree, *node, outMatrix);
}
bool SceneWorld::TryComputeEntityWorldBounds(EntityHandle h, SpatialEntityBounds& outBounds) const noexcept {
    outBounds = SpatialEntityBounds{};
    Transform2D worldMatrix{};
    if (!TryResolveEntityWorldMatrix(h, worldMatrix)) {
        return false;
    }
    WorldAabb2D box{};
    bool hasExtent = false;
    if (!ComputeEntityWorldAabb(*this, h, worldMatrix, true, box, &hasExtent)) {
        return false;
    }
    outBounds.worldPosition = Vec2(worldMatrix.m02, worldMatrix.m12);
    outBounds.minX = box.minX;
    outBounds.minY = box.minY;
    outBounds.maxX = box.maxX;
    outBounds.maxY = box.maxY;
    outBounds.hasExtent = hasExtent;
    return true;
}
bool SceneWorld::EnsureSpatialGridReady() const noexcept {
    if (m_spatialGrid.storage.IsEmpty() || m_entities.AliveCount() <= kSpatialGridThreshold || m_tree.HasDirtyNodes()) {
        return false;
    }
    if (m_spatialGrid.built && !m_spatialGrid.dirty) {
        return true;
    }
    const uint32_t high = m_entities.HighWaterMark();
    const uint32_t wordCount = (high + 63u) / 64u;
    bool hasOriginBounds = false;
    double worldMinX = 0.0;
    double worldMaxX = 0.0;
    double worldMinY = 0.0;
    double worldMaxY = 0.0;
    double extentSum = 0.0;
    uint32_t validCount = 0u;
    for (uint32_t w = 0u; w < wordCount; ++w) {
        uint64_t occ = OccupiedSlotWord(w, high);
        while (occ != 0u) {
            const uint32_t bit = LowestBit64(occ);
            occ &= (occ - 1u);
            const uint32_t i = w * 64u + bit;
            const EntityHandle h = m_entities.At(i);
            if (!h.IsValid()) {
                continue;
            }
            const HierarchyComponent* node = m_tree.Get(h);
            if (!node) {
                continue;
            }
            if (!Hierarchy::Finite(node->worldMatrix)) {
                m_spatialGrid.built = false;
                return false;
            }
            WorldAabb2D box{};
            if (!ComputeEntityWorldAabb(*this, h, node->worldMatrix, true, box)) {
                m_spatialGrid.built = false;
                return false;
            }
            const double wx = static_cast<double>(node->worldMatrix.m02);
            const double wy = static_cast<double>(node->worldMatrix.m12);
            const double uMinX = box.minX < wx ? box.minX : wx;
            const double uMaxX = box.maxX > wx ? box.maxX : wx;
            const double uMinY = box.minY < wy ? box.minY : wy;
            const double uMaxY = box.maxY > wy ? box.maxY : wy;
            const double extX = uMaxX - uMinX;
            const double extY = uMaxY - uMinY;
            const double maxExt = extX > extY ? extX : extY;
            if (isfinite(maxExt) && maxExt < 1e9) {
                extentSum += maxExt;
            }
            if (!hasOriginBounds) {
                worldMinX = worldMaxX = wx;
                worldMinY = worldMaxY = wy;
                hasOriginBounds = true;
            } else {
                if (wx < worldMinX) worldMinX = wx;
                if (wx > worldMaxX) worldMaxX = wx;
                if (wy < worldMinY) worldMinY = wy;
                if (wy > worldMaxY) worldMaxY = wy;
            }
            ++validCount;
        }
    }
    if (validCount <= kSpatialGridThreshold) {
        m_spatialGrid.built = false;
        return false;
    }
    const double avgExtent = extentSum / static_cast<double>(validCount);
    const double spanX = worldMaxX - worldMinX;
    const double spanY = worldMaxY - worldMinY;
    const double area = spanX * spanY;
    double densityCell = 64.0;
    if (isfinite(area) && area > 0.0) {
        densityCell = sqrt(area / static_cast<double>(validCount)) * 1.5;
    } else {
        const double maxSpan = spanX > spanY ? spanX : spanY;
        if (isfinite(maxSpan) && maxSpan > 0.0) {
            densityCell = maxSpan / sqrt(static_cast<double>(validCount));
        }
    }
    double cellSize = densityCell;
    const double minExtentCell = avgExtent * 2.0 > 16.0 ? (avgExtent * 2.0) : 16.0;
    if (cellSize < minExtentCell) {
        cellSize = minExtentCell;
    }
    if (!isfinite(cellSize) || cellSize <= 0.0) {
        cellSize = 64.0;
    }
    const double invCellSize = 1.0 / cellSize;
    m_spatialGrid.cellSize = cellSize;
    m_spatialGrid.invCellSize = invCellSize;

    uint32_t* const basePtr = m_spatialGrid.storage.Data();
    const uint32_t bucketCount = m_spatialGrid.bucketCount;
    const uint32_t bucketMask = bucketCount - 1u;
    const uint32_t entryCap = m_spatialGrid.entryCap;
    uint32_t* const cellHeads = basePtr;
    uint32_t* const entrySlots = cellHeads + bucketCount;
    uint32_t* const entryNext = entrySlots + entryCap;
    uint32_t* const largeSlots = entryNext + entryCap + m_spatialGrid.capacity;

    for (uint32_t b = 0u; b < bucketCount; ++b) {
        cellHeads[b] = kInvalidSlot;
    }
    uint32_t entryCount = 0u;
    uint32_t largeCount = 0u;
    constexpr double kCoordLimit = 1e9;
    for (uint32_t w = 0u; w < wordCount; ++w) {
        uint64_t occ = OccupiedSlotWord(w, high);
        while (occ != 0u) {
            const uint32_t bit = LowestBit64(occ);
            occ &= (occ - 1u);
            const uint32_t i = w * 64u + bit;
            const EntityHandle h = m_entities.At(i);
            if (!h.IsValid()) {
                continue;
            }
            const HierarchyComponent* node = m_tree.Get(h);
            if (!node) {
                continue;
            }
            WorldAabb2D box{};
            (void)ComputeEntityWorldAabb(*this, h, node->worldMatrix, true, box);
            const double wx = static_cast<double>(node->worldMatrix.m02);
            const double wy = static_cast<double>(node->worldMatrix.m12);
            const double uMinX = box.minX < wx ? box.minX : wx;
            const double uMaxX = box.maxX > wx ? box.maxX : wx;
            const double uMinY = box.minY < wy ? box.minY : wy;
            const double uMaxY = box.maxY > wy ? box.maxY : wy;
            const double fx0 = floor(uMinX * invCellSize);
            const double fx1 = floor(uMaxX * invCellSize);
            const double fy0 = floor(uMinY * invCellSize);
            const double fy1 = floor(uMaxY * invCellSize);
            bool putInLarge = true;
            if (isfinite(fx0) && isfinite(fx1) && isfinite(fy0) && isfinite(fy1) && fx0 >= -kCoordLimit &&
                fx1 <= kCoordLimit && fy0 >= -kCoordLimit && fy1 <= kCoordLimit) {
                const double spanCellsX = fx1 - fx0 + 1.0;
                const double spanCellsY = fy1 - fy0 + 1.0;
                const double totalCells = spanCellsX * spanCellsY;
                if (totalCells >= 1.0 && totalCells <= static_cast<double>(kMaxSpatialCellsPerEntity)) {
                    const uint32_t needed = static_cast<uint32_t>(totalCells);
                    if (entryCount + needed <= entryCap) {
                        const int32_t ix0 = static_cast<int32_t>(fx0);
                        const int32_t ix1 = static_cast<int32_t>(fx1);
                        const int32_t iy0 = static_cast<int32_t>(fy0);
                        const int32_t iy1 = static_cast<int32_t>(fy1);
                        for (int32_t cy = iy0; cy <= iy1; ++cy) {
                            for (int32_t cx = ix0; cx <= ix1; ++cx) {
                                const uint32_t bucket = HashGridCell(cx, cy) & bucketMask;
                                const uint32_t e = entryCount++;
                                entrySlots[e] = i;
                                entryNext[e] = cellHeads[bucket];
                                cellHeads[bucket] = e;
                            }
                        }
                        putInLarge = false;
                    }
                }
            }
            if (putInLarge) {
                largeSlots[largeCount++] = i;
            }
        }
    }
    m_spatialGrid.entryCount = entryCount;
    m_spatialGrid.largeCount = largeCount;
    m_spatialGrid.built = true;
    m_spatialGrid.dirty = false;
    return true;
}
Result<SpatialQueryResult> SceneWorld::QueryEntitiesInRect(const Rect2& rect, Span<EntityHandle> outHandles,
                                                           const SpatialQueryFilter& filter) const noexcept {
    if (m_committing) {
        return scene::Fail(ErrorCode::InvalidState, "spatial query during commit");
    }
    if (!IsValidBoundsMode(filter.boundsMode) || (outHandles.Size() > 0u && outHandles.Data() == nullptr)) {
        return scene::Fail(ErrorCode::InvalidArgument, "invalid spatial query arguments");
    }
    if (!rect.IsFinite() || !rect.End().IsFinite() || rect.size.x < 0.0f || rect.size.y < 0.0f) {
        return scene::Fail(ErrorCode::InvalidArgument, "invalid query rect");
    }
    SpatialQueryResult summary{};
    if (filter.layerMask == 0u || m_entities.AliveCount() == 0u) {
        return summary;
    }
    const double rectMinX = static_cast<double>(rect.position.x);
    const double rectMinY = static_cast<double>(rect.position.y);
    const double rectMaxX = rectMinX + static_cast<double>(rect.size.x);
    const double rectMaxY = rectMinY + static_cast<double>(rect.size.y);
    const bool useBounds = filter.boundsMode != SpatialBoundsMode::PositionOnly;
    const uint32_t outCap =
        outHandles.Size() > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(outHandles.Size());
    const uint32_t high = m_entities.HighWaterMark();
    const uint32_t wordCount = (high + 63u) / 64u;
    bool heapBuilt = false;

    // DEFECT-CORE22-01: when dirty nodes exist and outCap > 0, preflight world-matrix/bounds
    // finiteness before writing any handle so ErrorCode::Overflow leaves outHandles unmodified.
    if (outCap > 0u && m_tree.HasDirtyNodes()) {
        for (uint32_t w = 0u; w < wordCount; ++w) {
            uint64_t occ = OccupiedSlotWord(w, high);
            while (occ != 0u) {
                const uint32_t bit = LowestBit64(occ);
                occ &= (occ - 1u);
                const uint32_t i = w * 64u + bit;
                const EntityHandle h = m_entities.At(i);
                if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                    continue;
                }
                const HierarchyComponent* node = m_tree.Get(h);
                if (!node) {
                    continue;
                }
                Transform2D worldMatrix{};
                if (!ResolveEntityWorldMatrix(m_tree, *node, worldMatrix)) {
                    return scene::Fail(ErrorCode::Overflow, "world matrix", i);
                }
                WorldAabb2D box{};
                if (!ComputeEntityWorldAabb(*this, h, worldMatrix, useBounds, box)) {
                    return scene::Fail(ErrorCode::Overflow, "world bounds", i);
                }
            }
        }
    }

    if (EnsureSpatialGridReady()) {
        const double invCell = m_spatialGrid.invCellSize;
        const double fx0 = floor(rectMinX * invCell);
        const double fx1 = floor(rectMaxX * invCell);
        const double fy0 = floor(rectMinY * invCell);
        const double fy1 = floor(rectMaxY * invCell);
        constexpr double kCoordLimit = 1e9;
        if (isfinite(fx0) && isfinite(fx1) && isfinite(fy0) && isfinite(fy1) && fx0 >= -kCoordLimit &&
            fx1 <= kCoordLimit && fy0 >= -kCoordLimit && fy1 <= kCoordLimit) {
            const double cellsX = fx1 - fx0 + 1.0;
            const double cellsY = fy1 - fy0 + 1.0;
            const double totalCells = cellsX * cellsY;
            const uint32_t alive = m_entities.AliveCount();
            const uint32_t cellLimit = (m_spatialGrid.bucketCount / 2u) < (alive / 2u)
                                           ? (m_spatialGrid.bucketCount / 2u)
                                           : (alive / 2u);
            if (totalCells >= 1.0 && totalCells <= static_cast<double>(cellLimit)) {
                uint32_t* const basePtr = m_spatialGrid.storage.Data();
                const uint32_t bucketCount = m_spatialGrid.bucketCount;
                const uint32_t bucketMask = bucketCount - 1u;
                const uint32_t entryCap = m_spatialGrid.entryCap;
                const uint32_t* const cellHeads = basePtr;
                const uint32_t* const entrySlots = cellHeads + bucketCount;
                const uint32_t* const entryNext = entrySlots + entryCap;
                uint32_t* const visitStamps = basePtr + bucketCount + entryCap * 2u;
                const uint32_t* const largeSlots = visitStamps + m_spatialGrid.capacity;

                if (++m_spatialGrid.stamp == 0u) {
                    memset(visitStamps, 0, static_cast<size_t>(m_spatialGrid.capacity) * sizeof(uint32_t));
                    m_spatialGrid.stamp = 1u;
                }
                const uint32_t stamp = m_spatialGrid.stamp;
                auto visitSlot = [&](uint32_t slot) noexcept {
                    if (visitStamps[slot] == stamp) {
                        return;
                    }
                    visitStamps[slot] = stamp;
                    const EntityHandle h = m_entities.At(slot);
                    if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                        return;
                    }
                    const HierarchyComponent* node = m_tree.Get(h);
                    if (!node) {
                        return;
                    }
                    WorldAabb2D box{};
                    (void)ComputeEntityWorldAabb(*this, h, node->worldMatrix, useBounds, box);
                    if (box.minX > rectMaxX || box.maxX < rectMinX || box.minY > rectMaxY || box.maxY < rectMinY) {
                        return;
                    }
                    if (filter.predicate != nullptr && !filter.predicate(*this, h, filter.predicateUserData)) {
                        return;
                    }
                    CollectCanonicalBounded(*this, h, outHandles, outCap, summary.written, summary.totalMatched,
                                            heapBuilt);
                };
                for (uint32_t k = 0u; k < m_spatialGrid.largeCount; ++k) {
                    visitSlot(largeSlots[k]);
                }
                const int32_t ix0 = static_cast<int32_t>(fx0);
                const int32_t ix1 = static_cast<int32_t>(fx1);
                const int32_t iy0 = static_cast<int32_t>(fy0);
                const int32_t iy1 = static_cast<int32_t>(fy1);
                for (int32_t cy = iy0; cy <= iy1; ++cy) {
                    for (int32_t cx = ix0; cx <= ix1; ++cx) {
                        uint32_t e = cellHeads[HashGridCell(cx, cy) & bucketMask];
                        while (e != kInvalidSlot) {
                            visitSlot(entrySlots[e]);
                            e = entryNext[e];
                        }
                    }
                }
                SortEntityHandlesAscending(*this, outHandles.Data(), summary.written, heapBuilt);
                summary.truncated = summary.totalMatched > outCap;
                return summary;
            }
        }
    }

    for (uint32_t w = 0u; w < wordCount; ++w) {
        uint64_t occ = OccupiedSlotWord(w, high);
        while (occ != 0u) {
            const uint32_t bit = LowestBit64(occ);
            occ &= (occ - 1u);
            const uint32_t i = w * 64u + bit;
            const EntityHandle h = m_entities.At(i);
            if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                continue;
            }
            const HierarchyComponent* node = m_tree.Get(h);
            if (!node) {
                continue;
            }
            Transform2D worldMatrix{};
            if (!ResolveEntityWorldMatrix(m_tree, *node, worldMatrix)) {
                return scene::Fail(ErrorCode::Overflow, "world matrix", i);
            }
            WorldAabb2D box{};
            if (!ComputeEntityWorldAabb(*this, h, worldMatrix, useBounds, box)) {
                return scene::Fail(ErrorCode::Overflow, "world bounds", i);
            }
            if (box.minX > rectMaxX || box.maxX < rectMinX || box.minY > rectMaxY || box.maxY < rectMinY) {
                continue;
            }
            if (filter.predicate != nullptr && !filter.predicate(*this, h, filter.predicateUserData)) {
                continue;
            }
            CollectCanonicalBounded(*this, h, outHandles, outCap, summary.written, summary.totalMatched, heapBuilt);
        }
    }
    SortEntityHandlesAscending(*this, outHandles.Data(), summary.written, heapBuilt);
    summary.truncated = summary.totalMatched > outCap;
    return summary;
}
Result<SpatialQueryResult> SceneWorld::QueryEntitiesInRadius(Vec2 center, float radius, Span<EntityHandle> outHandles,
                                                             const SpatialQueryFilter& filter) const noexcept {
    if (m_committing) {
        return scene::Fail(ErrorCode::InvalidState, "spatial query during commit");
    }
    if (!IsValidBoundsMode(filter.boundsMode) || (outHandles.Size() > 0u && outHandles.Data() == nullptr)) {
        return scene::Fail(ErrorCode::InvalidArgument, "invalid spatial query arguments");
    }
    if (!center.IsFinite() || !IsFiniteFloat(radius) || radius < 0.0f) {
        return scene::Fail(ErrorCode::InvalidArgument, "invalid query radius or center");
    }
    SpatialQueryResult summary{};
    if (filter.layerMask == 0u || m_entities.AliveCount() == 0u) {
        return summary;
    }
    const double cx = static_cast<double>(center.x);
    const double cy = static_cast<double>(center.y);
    const double radiusD = static_cast<double>(radius);
    const double radiusSq = radiusD * radiusD;
    const bool useBounds = filter.boundsMode != SpatialBoundsMode::PositionOnly;
    const uint32_t outCap =
        outHandles.Size() > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(outHandles.Size());
    const uint32_t high = m_entities.HighWaterMark();
    const uint32_t wordCount = (high + 63u) / 64u;
    bool heapBuilt = false;

    // DEFECT-CORE22-01: preflight overflow before touching outHandles on dirty worlds.
    if (outCap > 0u && m_tree.HasDirtyNodes()) {
        for (uint32_t w = 0u; w < wordCount; ++w) {
            uint64_t occ = OccupiedSlotWord(w, high);
            while (occ != 0u) {
                const uint32_t bit = LowestBit64(occ);
                occ &= (occ - 1u);
                const uint32_t i = w * 64u + bit;
                const EntityHandle h = m_entities.At(i);
                if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                    continue;
                }
                const HierarchyComponent* node = m_tree.Get(h);
                if (!node) {
                    continue;
                }
                Transform2D worldMatrix{};
                if (!ResolveEntityWorldMatrix(m_tree, *node, worldMatrix)) {
                    return scene::Fail(ErrorCode::Overflow, "world matrix", i);
                }
                WorldAabb2D box{};
                if (!ComputeEntityWorldAabb(*this, h, worldMatrix, useBounds, box)) {
                    return scene::Fail(ErrorCode::Overflow, "world bounds", i);
                }
            }
        }
    }

    if (EnsureSpatialGridReady()) {
        const double invCell = m_spatialGrid.invCellSize;
        const double fx0 = floor((cx - radiusD) * invCell);
        const double fx1 = floor((cx + radiusD) * invCell);
        const double fy0 = floor((cy - radiusD) * invCell);
        const double fy1 = floor((cy + radiusD) * invCell);
        constexpr double kCoordLimit = 1e9;
        if (isfinite(fx0) && isfinite(fx1) && isfinite(fy0) && isfinite(fy1) && fx0 >= -kCoordLimit &&
            fx1 <= kCoordLimit && fy0 >= -kCoordLimit && fy1 <= kCoordLimit) {
            const double cellsX = fx1 - fx0 + 1.0;
            const double cellsY = fy1 - fy0 + 1.0;
            const double totalCells = cellsX * cellsY;
            const uint32_t alive = m_entities.AliveCount();
            const uint32_t cellLimit = (m_spatialGrid.bucketCount / 2u) < (alive / 2u)
                                           ? (m_spatialGrid.bucketCount / 2u)
                                           : (alive / 2u);
            if (totalCells >= 1.0 && totalCells <= static_cast<double>(cellLimit)) {
                uint32_t* const basePtr = m_spatialGrid.storage.Data();
                const uint32_t bucketCount = m_spatialGrid.bucketCount;
                const uint32_t bucketMask = bucketCount - 1u;
                const uint32_t entryCap = m_spatialGrid.entryCap;
                const uint32_t* const cellHeads = basePtr;
                const uint32_t* const entrySlots = cellHeads + bucketCount;
                const uint32_t* const entryNext = entrySlots + entryCap;
                uint32_t* const visitStamps = basePtr + bucketCount + entryCap * 2u;
                const uint32_t* const largeSlots = visitStamps + m_spatialGrid.capacity;

                if (++m_spatialGrid.stamp == 0u) {
                    memset(visitStamps, 0, static_cast<size_t>(m_spatialGrid.capacity) * sizeof(uint32_t));
                    m_spatialGrid.stamp = 1u;
                }
                const uint32_t stamp = m_spatialGrid.stamp;
                auto visitSlot = [&](uint32_t slot) noexcept {
                    if (visitStamps[slot] == stamp) {
                        return;
                    }
                    visitStamps[slot] = stamp;
                    const EntityHandle h = m_entities.At(slot);
                    if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                        return;
                    }
                    const HierarchyComponent* node = m_tree.Get(h);
                    if (!node) {
                        return;
                    }
                    WorldAabb2D box{};
                    (void)ComputeEntityWorldAabb(*this, h, node->worldMatrix, useBounds, box);
                    const double distSq = PointToAabbDistanceSquared(cx, cy, box);
                    if (!(distSq <= radiusSq)) {
                        return;
                    }
                    if (filter.predicate != nullptr && !filter.predicate(*this, h, filter.predicateUserData)) {
                        return;
                    }
                    CollectCanonicalBounded(*this, h, outHandles, outCap, summary.written, summary.totalMatched,
                                            heapBuilt);
                };
                for (uint32_t k = 0u; k < m_spatialGrid.largeCount; ++k) {
                    visitSlot(largeSlots[k]);
                }
                const int32_t ix0 = static_cast<int32_t>(fx0);
                const int32_t ix1 = static_cast<int32_t>(fx1);
                const int32_t iy0 = static_cast<int32_t>(fy0);
                const int32_t iy1 = static_cast<int32_t>(fy1);
                for (int32_t gy = iy0; gy <= iy1; ++gy) {
                    for (int32_t gx = ix0; gx <= ix1; ++gx) {
                        uint32_t e = cellHeads[HashGridCell(gx, gy) & bucketMask];
                        while (e != kInvalidSlot) {
                            visitSlot(entrySlots[e]);
                            e = entryNext[e];
                        }
                    }
                }
                SortEntityHandlesAscending(*this, outHandles.Data(), summary.written, heapBuilt);
                summary.truncated = summary.totalMatched > outCap;
                return summary;
            }
        }
    }

    for (uint32_t w = 0u; w < wordCount; ++w) {
        uint64_t occ = OccupiedSlotWord(w, high);
        while (occ != 0u) {
            const uint32_t bit = LowestBit64(occ);
            occ &= (occ - 1u);
            const uint32_t i = w * 64u + bit;
            const EntityHandle h = m_entities.At(i);
            if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                continue;
            }
            const HierarchyComponent* node = m_tree.Get(h);
            if (!node) {
                continue;
            }
            Transform2D worldMatrix{};
            if (!ResolveEntityWorldMatrix(m_tree, *node, worldMatrix)) {
                return scene::Fail(ErrorCode::Overflow, "world matrix", i);
            }
            WorldAabb2D box{};
            if (!ComputeEntityWorldAabb(*this, h, worldMatrix, useBounds, box)) {
                return scene::Fail(ErrorCode::Overflow, "world bounds", i);
            }
            const double distSq = PointToAabbDistanceSquared(cx, cy, box);
            if (!(distSq <= radiusSq)) {
                continue;
            }
            if (filter.predicate != nullptr && !filter.predicate(*this, h, filter.predicateUserData)) {
                continue;
            }
            CollectCanonicalBounded(*this, h, outHandles, outCap, summary.written, summary.totalMatched, heapBuilt);
        }
    }
    SortEntityHandlesAscending(*this, outHandles.Data(), summary.written, heapBuilt);
    summary.truncated = summary.totalMatched > outCap;
    return summary;
}
Result<Optional<NearestEntityMatch>> SceneWorld::FindNearestEntityImpl(Vec2 origin, bool hasMaxRadius, float maxRadius,
                                                                       const SpatialQueryFilter& filter) const noexcept {
    if (m_committing) {
        return scene::Fail(ErrorCode::InvalidState, "spatial query during commit");
    }
    if (!IsValidBoundsMode(filter.boundsMode)) {
        return scene::Fail(ErrorCode::InvalidArgument, "invalid spatial boundsMode");
    }
    if (!origin.IsFinite()) {
        return scene::Fail(ErrorCode::InvalidArgument, "non-finite query origin");
    }
    if (hasMaxRadius && (!IsFiniteFloat(maxRadius) || maxRadius < 0.0f)) {
        return scene::Fail(ErrorCode::InvalidArgument, "invalid maxRadius");
    }
    if (filter.layerMask == 0u || m_entities.AliveCount() == 0u) {
        return Optional<NearestEntityMatch>{};
    }
    const double ox = static_cast<double>(origin.x);
    const double oy = static_cast<double>(origin.y);
    const double maxRadiusD = hasMaxRadius ? static_cast<double>(maxRadius) : 0.0;
    const double maxRadiusSq = hasMaxRadius ? (maxRadiusD * maxRadiusD) : 0.0;
    const bool useBounds = filter.boundsMode == SpatialBoundsMode::EntityBounds;
    const uint32_t high = m_entities.HighWaterMark();
    const uint32_t wordCount = (high + 63u) / 64u;
    const double maxFloat = static_cast<double>(std::numeric_limits<float>::max());
    bool hasBest = false;
    double bestDistSq = 0.0;
    NearestEntityMatch best{};

    auto considerRefreshedSlot = [&](uint32_t slot) noexcept {
        const EntityHandle h = m_entities.At(slot);
        if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
            return;
        }
        const HierarchyComponent* node = m_tree.Get(h);
        if (!node) {
            return;
        }
        const Transform2D& worldMatrix = node->worldMatrix;
        double distSq = 0.0;
        if (useBounds) {
            WorldAabb2D box{};
            (void)ComputeEntityWorldAabb(*this, h, worldMatrix, true, box);
            distSq = PointToAabbDistanceSquared(ox, oy, box);
        } else {
            const double dx = static_cast<double>(worldMatrix.m02) - ox;
            const double dy = static_cast<double>(worldMatrix.m12) - oy;
            distSq = dx * dx + dy * dy;
        }
        if (hasMaxRadius && !(distSq <= maxRadiusSq)) {
            return;
        }
        const EntityUUID id = Id(h);
        if (hasBest) {
            if (distSq > bestDistSq) {
                return;
            }
            if (distSq == bestDistSq && !IsCanonicalEntityBefore(id, h, best.id, best.handle)) {
                return;
            }
        }
        if (filter.predicate != nullptr && !filter.predicate(*this, h, filter.predicateUserData)) {
            return;
        }
        hasBest = true;
        bestDistSq = distSq;
        best.handle = h;
        best.id = id;
        best.worldPosition = Vec2(worldMatrix.m02, worldMatrix.m12);
        best.distanceSquared = distSq > maxFloat ? std::numeric_limits<float>::max() : static_cast<float>(distSq);
    };

    if (EnsureSpatialGridReady()) {
        const double cellSize = m_spatialGrid.cellSize;
        const double invCell = m_spatialGrid.invCellSize;
        constexpr double kCoordLimit = 1e9;
        uint32_t* const basePtr = m_spatialGrid.storage.Data();
        const uint32_t bucketCount = m_spatialGrid.bucketCount;
        const uint32_t bucketMask = bucketCount - 1u;
        const uint32_t entryCap = m_spatialGrid.entryCap;
        const uint32_t* const cellHeads = basePtr;
        const uint32_t* const entrySlots = cellHeads + bucketCount;
        const uint32_t* const entryNext = entrySlots + entryCap;
        uint32_t* const visitStamps = basePtr + bucketCount + entryCap * 2u;
        const uint32_t* const largeSlots = visitStamps + m_spatialGrid.capacity;

        if (hasMaxRadius) {
            const double fx0 = floor((ox - maxRadiusD) * invCell);
            const double fx1 = floor((ox + maxRadiusD) * invCell);
            const double fy0 = floor((oy - maxRadiusD) * invCell);
            const double fy1 = floor((oy + maxRadiusD) * invCell);
            if (isfinite(fx0) && isfinite(fx1) && isfinite(fy0) && isfinite(fy1) && fx0 >= -kCoordLimit &&
                fx1 <= kCoordLimit && fy0 >= -kCoordLimit && fy1 <= kCoordLimit) {
                const double totalCells = (fx1 - fx0 + 1.0) * (fy1 - fy0 + 1.0);
                const uint32_t alive = m_entities.AliveCount();
                const uint32_t cellLimit = 1024u < (alive / 2u) ? 1024u : (alive / 2u);
                if (totalCells >= 1.0 && totalCells <= static_cast<double>(cellLimit)) {
                    if (++m_spatialGrid.stamp == 0u) {
                        memset(visitStamps, 0, static_cast<size_t>(m_spatialGrid.capacity) * sizeof(uint32_t));
                        m_spatialGrid.stamp = 1u;
                    }
                    const uint32_t stamp = m_spatialGrid.stamp;
                    auto visitSlot = [&](uint32_t slot) noexcept {
                        if (visitStamps[slot] == stamp) {
                            return;
                        }
                        visitStamps[slot] = stamp;
                        considerRefreshedSlot(slot);
                    };
                    for (uint32_t k = 0u; k < m_spatialGrid.largeCount; ++k) {
                        visitSlot(largeSlots[k]);
                    }
                    const int32_t ix0 = static_cast<int32_t>(fx0);
                    const int32_t ix1 = static_cast<int32_t>(fx1);
                    const int32_t iy0 = static_cast<int32_t>(fy0);
                    const int32_t iy1 = static_cast<int32_t>(fy1);
                    for (int32_t gy = iy0; gy <= iy1; ++gy) {
                        for (int32_t gx = ix0; gx <= ix1; ++gx) {
                            uint32_t e = cellHeads[HashGridCell(gx, gy) & bucketMask];
                            while (e != kInvalidSlot) {
                                visitSlot(entrySlots[e]);
                                e = entryNext[e];
                            }
                        }
                    }
                    if (!hasBest) {
                        return Optional<NearestEntityMatch>{};
                    }
                    return Optional<NearestEntityMatch>(best);
                }
            }
        } else {
            const double fx = floor(ox * invCell);
            const double fy = floor(oy * invCell);
            if (isfinite(fx) && isfinite(fy) && fx >= -kCoordLimit && fx <= kCoordLimit && fy >= -kCoordLimit &&
                fy <= kCoordLimit) {
                if (++m_spatialGrid.stamp == 0u) {
                    memset(visitStamps, 0, static_cast<size_t>(m_spatialGrid.capacity) * sizeof(uint32_t));
                    m_spatialGrid.stamp = 1u;
                }
                const uint32_t stamp = m_spatialGrid.stamp;
                auto visitSlot = [&](uint32_t slot) noexcept {
                    if (visitStamps[slot] == stamp) {
                        return;
                    }
                    visitStamps[slot] = stamp;
                    considerRefreshedSlot(slot);
                };
                auto visitCell = [&](int32_t gx, int32_t gy) noexcept {
                    uint32_t e = cellHeads[HashGridCell(gx, gy) & bucketMask];
                    while (e != kInvalidSlot) {
                        visitSlot(entrySlots[e]);
                        e = entryNext[e];
                    }
                };
                for (uint32_t k = 0u; k < m_spatialGrid.largeCount; ++k) {
                    visitSlot(largeSlots[k]);
                }
                const int32_t ocx = static_cast<int32_t>(fx);
                const int32_t ocy = static_cast<int32_t>(fy);
                bool provedOptimal = false;
                for (int32_t r = 0; r <= kMaxSpatialExpandRings; ++r) {
                    if (r == 0) {
                        visitCell(ocx, ocy);
                    } else {
                        for (int32_t dx = -r; dx <= r; ++dx) {
                            visitCell(ocx + dx, ocy - r);
                            visitCell(ocx + dx, ocy + r);
                        }
                        for (int32_t dy = -r + 1; dy <= r - 1; ++dy) {
                            visitCell(ocx - r, ocy + dy);
                            visitCell(ocx + r, ocy + dy);
                        }
                    }
                    if (hasBest) {
                        const double dL = ox - static_cast<double>(ocx - r) * cellSize;
                        const double dR = static_cast<double>(ocx + r + 1) * cellSize - ox;
                        const double dB = oy - static_cast<double>(ocy - r) * cellSize;
                        const double dT = static_cast<double>(ocy + r + 1) * cellSize - oy;
                        const double minX = dL < dR ? dL : dR;
                        const double minY = dB < dT ? dB : dT;
                        const double minD = minX < minY ? minX : minY;
                        if (minD > 0.0 && (minD * minD) > bestDistSq * (1.0 + 1e-12)) {
                            provedOptimal = true;
                            break;
                        }
                    }
                }
                if (!provedOptimal) {
                    for (uint32_t w = 0u; w < wordCount; ++w) {
                        uint64_t occ = OccupiedSlotWord(w, high);
                        while (occ != 0u) {
                            const uint32_t bit = LowestBit64(occ);
                            occ &= (occ - 1u);
                            visitSlot(w * 64u + bit);
                        }
                    }
                }
                if (!hasBest) {
                    return Optional<NearestEntityMatch>{};
                }
                return Optional<NearestEntityMatch>(best);
            }
        }
    }

    for (uint32_t w = 0u; w < wordCount; ++w) {
        uint64_t occ = OccupiedSlotWord(w, high);
        while (occ != 0u) {
            const uint32_t bit = LowestBit64(occ);
            occ &= (occ - 1u);
            const uint32_t i = w * 64u + bit;
            const EntityHandle h = m_entities.At(i);
            if (!h.IsValid() || !PassesSpatialFilter(*this, h, filter)) {
                continue;
            }
            const HierarchyComponent* node = m_tree.Get(h);
            if (!node) {
                continue;
            }
            Transform2D worldMatrix{};
            if (!ResolveEntityWorldMatrix(m_tree, *node, worldMatrix)) {
                return scene::Fail(ErrorCode::Overflow, "world matrix", i);
            }
            double distSq = 0.0;
            if (useBounds) {
                WorldAabb2D box{};
                if (!ComputeEntityWorldAabb(*this, h, worldMatrix, true, box)) {
                    return scene::Fail(ErrorCode::Overflow, "world bounds", i);
                }
                distSq = PointToAabbDistanceSquared(ox, oy, box);
            } else {
                const double dx = static_cast<double>(worldMatrix.m02) - ox;
                const double dy = static_cast<double>(worldMatrix.m12) - oy;
                distSq = dx * dx + dy * dy;
            }
            if (hasMaxRadius && !(distSq <= maxRadiusSq)) {
                continue;
            }
            const EntityUUID id = Id(h);
            if (hasBest) {
                if (distSq > bestDistSq) {
                    continue;
                }
                if (distSq == bestDistSq && !IsCanonicalEntityBefore(id, h, best.id, best.handle)) {
                    continue;
                }
            }
            if (filter.predicate != nullptr && !filter.predicate(*this, h, filter.predicateUserData)) {
                continue;
            }
            hasBest = true;
            bestDistSq = distSq;
            best.handle = h;
            best.id = id;
            best.worldPosition = Vec2(worldMatrix.m02, worldMatrix.m12);
            best.distanceSquared = distSq > maxFloat ? std::numeric_limits<float>::max() : static_cast<float>(distSq);
        }
    }
    if (!hasBest) {
        return Optional<NearestEntityMatch>{};
    }
    return Optional<NearestEntityMatch>(best);
}
Result<Optional<NearestEntityMatch>> SceneWorld::FindNearestEntity(Vec2 origin,
                                                                   const SpatialQueryFilter& filter) const noexcept {
    return FindNearestEntityImpl(origin, false, 0.0f, filter);
}
Result<Optional<NearestEntityMatch>> SceneWorld::FindNearestEntity(Vec2 origin, float maxRadius,
                                                                   const SpatialQueryFilter& filter) const noexcept {
    return FindNearestEntityImpl(origin, true, maxRadius, filter);
}
} // namespace nova
