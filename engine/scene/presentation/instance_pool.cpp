#include "instance_pool.hpp"

#include <math.h>

namespace nova::scene {
namespace {

template <typename T>
[[nodiscard]] bool GrowArrayChecked(Array<T>& arr, size_t minNeeded) noexcept {
    if (arr.Capacity() >= minNeeded) {
        return true;
    }
    size_t nextCap = arr.Capacity() == 0u ? 8u : arr.Capacity();
    while (nextCap < minNeeded) {
        size_t doubled = 0;
        if (!CheckAddSize(nextCap, nextCap, doubled)) {
            nextCap = minNeeded;
            break;
        }
        nextCap = doubled;
    }
    return arr.Reserve(nextCap);
}

} // namespace

PrefabInstancePool::PrefabInstancePool(uint64_t session, WorldKey worldKey, AllocatorContext allocator,
                                       uint32_t maxPendingTickets, uint32_t maxSlotGeneration) noexcept
    : m_alloc(allocator), m_session(session), m_worldKey(worldKey), m_maxPendingTickets(maxPendingTickets),
      m_maxSlotGeneration(maxSlotGeneration ? maxSlotGeneration : 1u), m_buckets(allocator), m_tickets(allocator) {}

void PrefabInstancePool::Reset() noexcept {
    m_buckets.Reset();
    m_tickets.Reset();
    m_completedFenceToken = 0u;
    if (m_catalogEpoch < UINT64_MAX) {
        ++m_catalogEpoch;
    }
}

uint32_t PrefabInstancePool::FindBucketIndex(const PoolBucketKey& key) const noexcept {
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_buckets.Size()); ++i) {
        if (m_buckets.Data()[i].key == key) {
            return i;
        }
    }
    return UINT32_MAX;
}

Result<PrefabInstancePool::PoolSlot*> PrefabInstancePool::ResolveSlotMutable(PoolInstanceRef ref) noexcept {
    if (m_worldKey == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid pool world key");
    }
    if (ref.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (ref.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world pool instance");
    }
    if (ref.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket");
    }
    Bucket& bucket = m_buckets.Data()[ref.bucketIndex];
    if (ref.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid slot");
    }
    if (ref.generation == 0u || ref.generation > m_maxSlotGeneration || ref.instanceId == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid instance generation or id");
    }
    PoolSlot& slot = bucket.slots.Data()[ref.slotIndex];
    if (slot.state != PoolSlotState::Active || slot.generation == 0u || slot.generation != ref.generation ||
        slot.activeInstanceId == 0u || slot.activeInstanceId != ref.instanceId) {
        return Fail(ErrorCode::StaleLease, "stale pool instance");
    }
    return &slot;
}

Result<const PrefabInstancePool::PoolSlot*> PrefabInstancePool::ResolveSlotConst(PoolInstanceRef ref) const noexcept {
    if (m_worldKey == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid pool world key");
    }
    if (ref.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (ref.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world pool instance");
    }
    if (ref.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket");
    }
    const Bucket& bucket = m_buckets.Data()[ref.bucketIndex];
    if (ref.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid slot");
    }
    if (ref.generation == 0u || ref.generation > m_maxSlotGeneration || ref.instanceId == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid instance generation or id");
    }
    const PoolSlot& slot = bucket.slots.Data()[ref.slotIndex];
    if (slot.state != PoolSlotState::Active || slot.generation == 0u || slot.generation != ref.generation ||
        slot.activeInstanceId == 0u || slot.activeInstanceId != ref.instanceId) {
        return Fail(ErrorCode::StaleLease, "stale pool instance");
    }
    return &slot;
}

void PrefabInstancePool::TryRecycleSlot(PoolSlot& slot) noexcept {
    if (slot.state == PoolSlotState::Retired) {
        return;
    }
    if (slot.state == PoolSlotState::DrainingTail) {
        return;
    }
    if (slot.retireAfterTail || slot.generation == 0u || slot.generation > m_maxSlotGeneration) {
        slot.retireAfterTail = false;
        slot.waitFenceToken = 0u;
        slot.runtimeState = {};
        slot.activeInstanceId = 0u;
        slot.instance = PrefabTreeInstance(m_alloc);
        slot.state = PoolSlotState::Retired;
        return;
    }
    if (slot.waitFenceToken > m_completedFenceToken) {
        slot.state = PoolSlotState::WaitingFence;
        return;
    }
    slot.waitFenceToken = 0u;
    slot.runtimeState = {};
    slot.activeInstanceId = 0u;
    slot.instance = PrefabTreeInstance(m_alloc);
    slot.state = PoolSlotState::Available;
}

Result<PoolBucketKey> PrefabInstancePool::PrepareAndPrewarm(const PresentationScene& scene, AssetGUID assetGuid,
                                                            uint64_t contentDigest, uint32_t layoutVersion,
                                                            const PrefabTree& tree, uint32_t prewarmCount,
                                                            uint32_t maxSlots,
                                                            PrefabTreeDiagnostic* outDiag) noexcept {
    if (m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool world or allocator");
    }
    if (scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid scene world key");
    }
    if (scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "pool world mismatch");
    }
    if (!IsValidAssetGuid(assetGuid) || layoutVersion == 0u || !maxSlots || maxSlots == UINT32_MAX ||
        prewarmCount > maxSlots) {
        return Fail(ErrorCode::InvalidArgument, "pool bucket params");
    }
    Result<void> valid = ValidatePrefabTree(tree, scene.Registry(), outDiag);
    if (!valid) {
        return valid.GetError();
    }

    const PoolBucketKey key{m_worldKey, m_catalogEpoch, assetGuid, contentDigest, layoutVersion};
    const uint32_t existing = FindBucketIndex(key);
    if (existing != UINT32_MAX) {
        return Fail(ErrorCode::AlreadyExists, "pool bucket already prepared");
    }
    if (m_buckets.Size() >= static_cast<size_t>(UINT32_MAX)) {
        return Fail(ErrorCode::OutOfCapacity, "pool bucket limit");
    }
    size_t neededBuckets = 0u;
    if (!CheckAddSize(m_buckets.Size(), 1u, neededBuckets)) {
        return Fail(ErrorCode::SizeOverflow, "pool bucket size overflow");
    }

    Result<PrefabTree> clonedPlan = tree.Clone(m_alloc);
    if (!clonedPlan) {
        return clonedPlan.GetError();
    }
    clonedPlan.Value().rootAssetGuid = assetGuid;

    Bucket bucket(m_alloc);
    bucket.key = key;
    bucket.plan = std::move(clonedPlan.Value());
    bucket.maxSlots = maxSlots;
    if (!bucket.slots.Reserve(maxSlots)) {
        return Fail(ErrorCode::OutOfMemory, "pool slots");
    }
    for (uint32_t i = 0; i < prewarmCount; ++i) {
        PoolSlot slot(m_alloc);
        slot.state = PoolSlotState::Available;
        slot.generation = 1u;
        slot.tailGeneration = 1u;
        if (!bucket.slots.TryPushBack(std::move(slot))) {
            return Fail(ErrorCode::OutOfMemory, "pool prewarm slots");
        }
    }

    if (!GrowArrayChecked(m_buckets, neededBuckets) || !m_buckets.TryPushBack(std::move(bucket))) {
        return Fail(ErrorCode::OutOfMemory, "pool buckets");
    }
    return key;
}

Result<PoolInstanceRef> PrefabInstancePool::AcquireFromBucket(PresentationScene& scene, uint32_t bucketIdx,
                                                              const PrefabTreeInstantiateOptions& options,
                                                              PrefabTreeDiagnostic* outDiag) noexcept {
    if (m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool world or allocator");
    }
    if (scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid scene world key");
    }
    if (scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (bucketIdx >= m_buckets.Size()) {
        return Fail(ErrorCode::NotFound, "pool bucket");
    }
    Bucket& bucket = m_buckets.Data()[bucketIdx];

    uint32_t chosenSlot = UINT32_MAX;
    for (uint32_t i = 0; i < static_cast<uint32_t>(bucket.slots.Size()); ++i) {
        const PoolSlot& candidate = bucket.slots.Data()[i];
        if (candidate.state == PoolSlotState::Available && candidate.generation != 0u &&
            candidate.generation <= m_maxSlotGeneration) {
            chosenSlot = i;
            break;
        }
    }
    const bool needNewSlot = (chosenSlot == UINT32_MAX);
    if (needNewSlot) {
        if (bucket.slots.Size() >= bucket.maxSlots) {
            return Fail(ErrorCode::OutOfCapacity, "pool bucket exhausted");
        }
        if (!bucket.slots.Reserve(bucket.maxSlots)) {
            return Fail(ErrorCode::OutOfMemory, "pool slots");
        }
    }

    PrefabTreeInstantiateOptions instOpts = options;
    instOpts.rootAssetGuid = bucket.key.assetGuid;
    Result<PrefabTreeInstance> inst = InstantiatePrefabTree(scene, bucket.plan, instOpts, m_alloc, outDiag);
    if (!inst) {
        return inst.GetError();
    }
    if (inst.Value().instanceId == 0u) {
        const EntityRef rootEntity = inst.Value().RootEntity();
        if (scene.IsAlive(rootEntity)) {
            SceneCommand destroyCmd = SceneCommand::MakeDestroy(m_alloc, rootEntity);
            (void)scene.CommitBatch(Span<const SceneCommand>(&destroyCmd, 1u));
        }
        return Fail(ErrorCode::InternalError, "invalid instance id");
    }

    if (needNewSlot) {
        chosenSlot = static_cast<uint32_t>(bucket.slots.Size());
        PoolSlot slot(m_alloc);
        slot.state = PoolSlotState::Available;
        slot.generation = 1u;
        slot.tailGeneration = 1u;
        if (!bucket.slots.TryPushBack(std::move(slot))) {
            const EntityRef rootEntity = inst.Value().RootEntity();
            if (scene.IsAlive(rootEntity)) {
                SceneCommand destroyCmd = SceneCommand::MakeDestroy(m_alloc, rootEntity);
                (void)scene.CommitBatch(Span<const SceneCommand>(&destroyCmd, 1u));
            }
            return Fail(ErrorCode::OutOfMemory, "pool slots");
        }
    }

    PoolSlot& slot = bucket.slots.Data()[chosenSlot];
    const bool reused = slot.hasBeenUsed;
    slot.hasBeenUsed = true;
    slot.retireAfterTail = false;
    slot.state = PoolSlotState::Active;
    slot.runtimeState = {};
    slot.activeInstanceId = inst.Value().instanceId;
    slot.instance = std::move(inst.Value());

    if (bucket.totalAcquisitions < UINT32_MAX) {
        ++bucket.totalAcquisitions;
    }
    if (reused && bucket.totalReuses < UINT32_MAX) {
        ++bucket.totalReuses;
    }
    uint32_t activeNow = 0u;
    for (size_t i = 0; i < bucket.slots.Size(); ++i) {
        if (bucket.slots.Data()[i].state == PoolSlotState::Active) {
            ++activeNow;
        }
    }
    if (activeNow > bucket.peakActive) {
        bucket.peakActive = activeNow;
    }

    return PoolInstanceRef{m_worldKey, bucketIdx, chosenSlot, slot.generation, slot.activeInstanceId};
}

Result<PoolInstanceRef> PrefabInstancePool::Acquire(PresentationScene& scene, const PoolBucketKey& key,
                                                    const PrefabTreeInstantiateOptions& options,
                                                    PrefabTreeDiagnostic* outDiag) noexcept {
    if (m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool world or allocator");
    }
    if (key.world == 0u || scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (key.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world pool acquire");
    }
    if (!key.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "invalid pool bucket key");
    }
    const uint32_t bucketIdx = FindBucketIndex(key);
    if (bucketIdx == UINT32_MAX) {
        return Fail(ErrorCode::NotFound, "pool bucket not found");
    }
    return AcquireFromBucket(scene, bucketIdx, options, outDiag);
}

Result<AsyncInstantiateTicket> PrefabInstancePool::RequestAsync(const PresentationScene& scene,
                                                                const PoolBucketKey& key, EntityRef parent,
                                                                bool parentIsRoot) noexcept {
    if (m_session == 0u || m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool session or world");
    }
    if (key.world == 0u || scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (key.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "async request world mismatch");
    }
    if (!key.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "invalid pool bucket key");
    }
    if (key.catalogEpoch != m_catalogEpoch) {
        return Fail(ErrorCode::StaleLease, "stale catalog epoch");
    }
    const uint32_t bucketIdx = FindBucketIndex(key);
    if (bucketIdx == UINT32_MAX) {
        return Fail(ErrorCode::NotFound, "pool bucket not found");
    }
    if (!parentIsRoot) {
        if (parent.world == 0u || !parent.local.IsValid() || parent.local.Generation() == 0u ||
            parent.local.TypeTag() == 0u) {
            return Fail(ErrorCode::InvalidHandle, "invalid async parent");
        }
        if (parent.world != m_worldKey) {
            return Fail(ErrorCode::CrossContext, "async parent world mismatch");
        }
        if (!scene.IsAlive(parent)) {
            return Fail(ErrorCode::InvalidHandle, "async parent dead");
        }
    }
    if (PendingTicketCount() >= m_maxPendingTickets) {
        return Fail(ErrorCode::OutOfCapacity, "async ticket capacity");
    }
    if (m_nextRequestId == UINT64_MAX) {
        return Fail(ErrorCode::Overflow, "async request id overflow");
    }
    size_t neededTickets = 0u;
    if (!CheckAddSize(m_tickets.Size(), 1u, neededTickets)) {
        return Fail(ErrorCode::SizeOverflow, "async ticket size overflow");
    }
    if (!GrowArrayChecked(m_tickets, neededTickets)) {
        return Fail(ErrorCode::OutOfMemory, "async tickets");
    }

    AsyncInstantiateTicket ticket{};
    ticket.session = m_session;
    ticket.world = m_worldKey;
    ticket.requestId = m_nextRequestId;
    ticket.catalogEpoch = m_catalogEpoch;
    ticket.bucketIndex = bucketIdx;
    ticket.assetGuid = key.assetGuid;
    ticket.contentDigest = key.contentDigest;
    ticket.parent = parent;
    ticket.parentIsRoot = parentIsRoot;

    if (!m_tickets.TryPushBack(TicketRecord{ticket, AsyncTicketState::Pending})) {
        return Fail(ErrorCode::OutOfMemory, "async tickets");
    }
    ++m_nextRequestId;
    return ticket;
}

Result<void> PrefabInstancePool::CancelAsync(const AsyncInstantiateTicket& ticket) noexcept {
    if (m_session == 0u || m_worldKey == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid pool session or world");
    }
    if (ticket.session == 0u || ticket.world == 0u || !ticket.IsValid()) {
        return Fail(ErrorCode::InvalidHandle, "invalid async ticket");
    }
    if (ticket.session != m_session || ticket.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cancel ticket cross context");
    }
    for (size_t i = 0; i < m_tickets.Size(); ++i) {
        TicketRecord& rec = m_tickets.Data()[i];
        if (rec.ticket.requestId == ticket.requestId && rec.ticket == ticket) {
            if (rec.state == AsyncTicketState::Published) {
                // Post-publish cancel does not implicitly destroy; caller must explicitly release.
                return Fail(ErrorCode::AlreadyExists, "ticket already published");
            }
            if (rec.state != AsyncTicketState::Pending) {
                return Fail(ErrorCode::StaleLease, "ticket not pending");
            }
            rec.state = AsyncTicketState::Canceled;
            return {};
        }
    }
    return Fail(ErrorCode::NotFound, "unknown async ticket");
}

Result<PoolInstanceRef> PrefabInstancePool::CompleteAsync(const AsyncInstantiateTicket& ticket,
                                                          PresentationScene& scene,
                                                          const PrefabTreeInstantiateOptions& options,
                                                          PrefabTreeDiagnostic* outDiag) noexcept {
    if (m_session == 0u || m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool session or world");
    }
    if (ticket.session == 0u || ticket.world == 0u || !ticket.IsValid() || scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid async ticket or scene world");
    }
    if (ticket.session != m_session || ticket.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "complete ticket cross context");
    }
    TicketRecord* rec = nullptr;
    for (size_t i = 0; i < m_tickets.Size(); ++i) {
        if (m_tickets.Data()[i].ticket.requestId == ticket.requestId && m_tickets.Data()[i].ticket == ticket) {
            rec = &m_tickets.Data()[i];
            break;
        }
    }
    if (!rec) {
        return Fail(ErrorCode::NotFound, "unknown async ticket");
    }
    if (rec->state == AsyncTicketState::Canceled) {
        return Fail(ErrorCode::Canceled, "ticket was canceled");
    }
    if (rec->state != AsyncTicketState::Pending) {
        return Fail(ErrorCode::StaleLease, "ticket already completed or failed");
    }
    if (ticket.catalogEpoch != m_catalogEpoch) {
        rec->state = AsyncTicketState::Failed;
        return Fail(ErrorCode::StaleLease, "ticket catalog epoch expired");
    }
    if (!ticket.parentIsRoot && !scene.IsAlive(ticket.parent)) {
        rec->state = AsyncTicketState::Failed;
        return Fail(ErrorCode::InvalidHandle, "async parent destroyed before publish");
    }

    PrefabTreeInstantiateOptions effectiveOpts = options;
    effectiveOpts.parent = ticket.parent;
    effectiveOpts.parentIsRoot = ticket.parentIsRoot;
    Result<PoolInstanceRef> acquired = AcquireFromBucket(scene, ticket.bucketIndex, effectiveOpts, outDiag);
    if (!acquired) {
        rec->state = AsyncTicketState::Failed;
        return acquired.GetError();
    }
    rec->state = AsyncTicketState::Published;
    return acquired;
}

Result<AsyncTicketState> PrefabInstancePool::TicketState(const AsyncInstantiateTicket& ticket) const noexcept {
    if (m_session == 0u || m_worldKey == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid pool session or world");
    }
    if (ticket.session == 0u || ticket.world == 0u || !ticket.IsValid()) {
        return Fail(ErrorCode::InvalidHandle, "invalid async ticket");
    }
    if (ticket.session != m_session || ticket.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "ticket cross context");
    }
    for (size_t i = 0; i < m_tickets.Size(); ++i) {
        if (m_tickets.Data()[i].ticket.requestId == ticket.requestId && m_tickets.Data()[i].ticket == ticket) {
            return m_tickets.Data()[i].state;
        }
    }
    return Fail(ErrorCode::NotFound, "unknown async ticket");
}

Result<void> PrefabInstancePool::Release(PresentationScene& scene, PoolInstanceRef ref, ReleaseTailPolicy tailPolicy,
                                         uint64_t pendingFenceToken, TailLeaseRef* outTailLease) noexcept {
    if (outTailLease) {
        *outTailLease = {};
    }
    if (m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool world or allocator");
    }
    if (ref.world == 0u || scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid world key");
    }
    if (ref.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world pool release");
    }
    if (!IsValidReleaseTailPolicy(tailPolicy)) {
        return Fail(ErrorCode::InvalidArgument, "invalid release tail policy");
    }
    if (tailPolicy == ReleaseTailPolicy::DetachTail && outTailLease == nullptr) {
        return Fail(ErrorCode::InvalidArgument, "detach tail requires outTailLease");
    }
    Result<PoolSlot*> resolved = ResolveSlotMutable(ref);
    if (!resolved) {
        return resolved.GetError();
    }
    PoolSlot& slot = *resolved.Value();

    // Capture detached world transform before destroying entities if tail policy requests it.
    Transform2D detachedTransform = Transform2D::Identity();
    const EntityRef rootEntity = slot.instance.RootEntity();
    if (const PresentationNode* rootNode = scene.GetNode(rootEntity)) {
        detachedTransform = rootNode->worldMatrix;
    }

    // Destroy the instance subtree in the scene FIRST (cascades to all children & components).
    // CommitBatch invokes no callbacks when postUpdateHook == nullptr; if it fails (e.g. OOM),
    // leave the pool slot intact so no live scene entities are orphaned.
    if (scene.IsAlive(rootEntity)) {
        SceneCommand destroyCmd = SceneCommand::MakeDestroy(m_alloc, rootEntity);
        Result<void> destroyRes = scene.CommitBatch(Span<const SceneCommand>(&destroyCmd, 1u));
        if (!destroyRes) {
            return destroyRes.GetError();
        }
    }

    // Invalidate visible handle generation & release slot instance ownership.
    const bool retireSlot = (slot.generation >= m_maxSlotGeneration || slot.generation == UINT32_MAX);
    if (!retireSlot) {
        ++slot.generation;
    }
    slot.activeInstanceId = 0u;
    slot.runtimeState = {};
    slot.instance = PrefabTreeInstance(m_alloc);

    if (tailPolicy == ReleaseTailPolicy::DetachTail) {
        slot.retireAfterTail = retireSlot;
        slot.waitFenceToken = retireSlot ? 0u : pendingFenceToken;
        slot.state = PoolSlotState::DrainingTail;
        *outTailLease =
            TailLeaseRef{m_worldKey, ref.bucketIndex, ref.slotIndex, slot.tailGeneration, detachedTransform};
        return {};
    }

    if (retireSlot) {
        slot.retireAfterTail = false;
        slot.waitFenceToken = 0u;
        slot.state = PoolSlotState::Retired;
        return {};
    }

    slot.retireAfterTail = false;
    slot.waitFenceToken = pendingFenceToken;
    slot.state = PoolSlotState::WaitingFence;
    TryRecycleSlot(slot);
    return {};
}

Result<void> PrefabInstancePool::CompleteTail(TailLeaseRef lease) noexcept {
    if (m_worldKey == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid pool world key");
    }
    if (lease.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid tail world key");
    }
    if (lease.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "tail lease world mismatch");
    }
    if (lease.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid tail bucket");
    }
    Bucket& bucket = m_buckets.Data()[lease.bucketIndex];
    if (lease.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid tail slot");
    }
    if (lease.tailGeneration == 0u || lease.tailGeneration > m_maxSlotGeneration) {
        return Fail(ErrorCode::InvalidHandle, "invalid tail generation");
    }
    PoolSlot& slot = bucket.slots.Data()[lease.slotIndex];
    if (slot.state != PoolSlotState::DrainingTail || slot.tailGeneration == 0u ||
        slot.tailGeneration != lease.tailGeneration) {
        return Fail(ErrorCode::StaleLease, "stale tail lease");
    }
    // Fail-closed retirement at max generation (or when slot generation exhausted): never wrap tailGeneration.
    if (slot.retireAfterTail || slot.tailGeneration >= m_maxSlotGeneration || slot.tailGeneration == UINT32_MAX) {
        slot.retireAfterTail = false;
        slot.waitFenceToken = 0u;
        slot.runtimeState = {};
        slot.activeInstanceId = 0u;
        slot.instance = PrefabTreeInstance(m_alloc);
        slot.state = PoolSlotState::Retired;
        return {};
    }
    ++slot.tailGeneration;
    slot.state = PoolSlotState::WaitingFence;
    TryRecycleSlot(slot);
    return {};
}

void PrefabInstancePool::NotifyFenceComplete(uint64_t completedFenceToken) noexcept {
    if (completedFenceToken <= m_completedFenceToken) {
        return;
    }
    m_completedFenceToken = completedFenceToken;
    for (size_t b = 0; b < m_buckets.Size(); ++b) {
        Bucket& bucket = m_buckets.Data()[b];
        for (size_t s = 0; s < bucket.slots.Size(); ++s) {
            PoolSlot& slot = bucket.slots.Data()[s];
            if (slot.state == PoolSlotState::WaitingFence) {
                TryRecycleSlot(slot);
            }
        }
    }
}

Result<const PrefabTreeInstance*> PrefabInstancePool::ResolveInstance(PoolInstanceRef ref) const noexcept {
    Result<const PoolSlot*> resolved = ResolveSlotConst(ref);
    if (!resolved) {
        return resolved.GetError();
    }
    return &resolved.Value()->instance;
}

Result<PoolInstanceState*> PrefabInstancePool::ResolveStateMutable(PoolInstanceRef ref) noexcept {
    Result<PoolSlot*> resolved = ResolveSlotMutable(ref);
    if (!resolved) {
        return resolved.GetError();
    }
    return &resolved.Value()->runtimeState;
}

Result<PoolInstanceState> PrefabInstancePool::ReadState(PoolInstanceRef ref) const noexcept {
    Result<const PoolSlot*> resolved = ResolveSlotConst(ref);
    if (!resolved) {
        return resolved.GetError();
    }
    return resolved.Value()->runtimeState;
}

Result<void> PrefabInstancePool::DeliverCallback(PoolInstanceRef ref, double deltaTime,
                                                 uint32_t materialTag) noexcept {
    if (!isfinite(deltaTime) || deltaTime < 0.0) {
        return Fail(ErrorCode::InvalidArgument, "invalid callback deltaTime");
    }
    Result<PoolInstanceState*> st = ResolveStateMutable(ref);
    if (!st) {
        return st.GetError();
    }
    const double nextPlaybackTime = st.Value()->playbackTime + deltaTime;
    if (!isfinite(nextPlaybackTime)) {
        return Fail(ErrorCode::Overflow, "callback playbackTime overflow");
    }
    if (st.Value()->callbackCount == UINT32_MAX) {
        return Fail(ErrorCode::Overflow, "callback count overflow");
    }
    st.Value()->playbackTime = nextPlaybackTime;
    st.Value()->materialOverrideTag = materialTag;
    ++st.Value()->callbackCount;
    return {};
}

Result<PoolBucketKey> PrefabInstancePool::HotReplace(const PresentationScene& scene, AssetGUID assetGuid,
                                                     uint64_t newContentDigest, uint32_t layoutVersion,
                                                     const PrefabTree& candidateTree, uint32_t prewarmCount,
                                                     uint32_t maxSlots, PrefabTreeDiagnostic* outDiag) noexcept {
    if (m_worldKey == 0u || !m_alloc.IsValid()) {
        return Fail(ErrorCode::InvalidState, "invalid pool world or allocator");
    }
    if (scene.World() == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid scene world key");
    }
    if (scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "hot replace world mismatch");
    }
    if (!IsValidAssetGuid(assetGuid) || layoutVersion == 0u || !maxSlots || maxSlots == UINT32_MAX ||
        prewarmCount > maxSlots) {
        return Fail(ErrorCode::InvalidArgument, "hot replace params");
    }
    // Validate candidate BEFORE advancing catalogEpoch or modifying any active bucket.
    Result<void> valid = ValidatePrefabTree(candidateTree, scene.Registry(), outDiag);
    if (!valid) {
        return valid.GetError();
    }
    if (m_catalogEpoch == UINT64_MAX) {
        return Fail(ErrorCode::Overflow, "catalog epoch overflow");
    }
    if (m_buckets.Size() >= static_cast<size_t>(UINT32_MAX)) {
        return Fail(ErrorCode::OutOfCapacity, "hot replace bucket limit");
    }
    size_t neededBuckets = 0u;
    if (!CheckAddSize(m_buckets.Size(), 1u, neededBuckets)) {
        return Fail(ErrorCode::SizeOverflow, "hot replace bucket size overflow");
    }

    Result<PrefabTree> clonedPlan = candidateTree.Clone(m_alloc);
    if (!clonedPlan) {
        return clonedPlan.GetError();
    }
    clonedPlan.Value().rootAssetGuid = assetGuid;

    const uint64_t nextEpoch = m_catalogEpoch + 1u;
    const PoolBucketKey newKey{m_worldKey, nextEpoch, assetGuid, newContentDigest, layoutVersion};

    Bucket bucket(m_alloc);
    bucket.key = newKey;
    bucket.plan = std::move(clonedPlan.Value());
    bucket.maxSlots = maxSlots;
    if (!bucket.slots.Reserve(maxSlots)) {
        return Fail(ErrorCode::OutOfMemory, "hot replace slots");
    }
    for (uint32_t i = 0; i < prewarmCount; ++i) {
        PoolSlot slot(m_alloc);
        slot.state = PoolSlotState::Available;
        slot.generation = 1u;
        slot.tailGeneration = 1u;
        if (!bucket.slots.TryPushBack(std::move(slot))) {
            return Fail(ErrorCode::OutOfMemory, "hot replace prewarm slots");
        }
    }
    if (!GrowArrayChecked(m_buckets, neededBuckets) || !m_buckets.TryPushBack(std::move(bucket))) {
        return Fail(ErrorCode::OutOfMemory, "hot replace bucket");
    }

    // Commit epoch advance ONLY after candidate bucket is fully built.
    m_catalogEpoch = nextEpoch;
    return newKey;
}

Result<PoolBucketStats> PrefabInstancePool::BucketStats(const PoolBucketKey& key) const noexcept {
    if (m_worldKey == 0u) {
        return Fail(ErrorCode::InvalidState, "invalid pool world key");
    }
    if (key.world == 0u) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket world key");
    }
    if (key.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world bucket stats");
    }
    if (!key.IsValid()) {
        return Fail(ErrorCode::InvalidArgument, "invalid bucket key");
    }
    const uint32_t idx = FindBucketIndex(key);
    if (idx == UINT32_MAX) {
        return Fail(ErrorCode::NotFound, "pool bucket");
    }
    const Bucket& b = m_buckets.Data()[idx];
    PoolBucketStats stats{};
    stats.maxSlots = b.maxSlots;
    stats.totalAcquisitions = b.totalAcquisitions;
    stats.totalReuses = b.totalReuses;
    stats.peakActive = b.peakActive;
    for (size_t i = 0; i < b.slots.Size(); ++i) {
        switch (b.slots.Data()[i].state) {
        case PoolSlotState::Available:
            ++stats.available;
            break;
        case PoolSlotState::Active:
            ++stats.active;
            break;
        case PoolSlotState::DrainingTail:
            ++stats.drainingTail;
            break;
        case PoolSlotState::WaitingFence:
            ++stats.waitingFence;
            break;
        case PoolSlotState::Retired:
            ++stats.retired;
            break;
        }
    }
    return stats;
}

uint32_t PrefabInstancePool::PendingTicketCount() const noexcept {
    uint32_t count = 0u;
    for (size_t i = 0; i < m_tickets.Size(); ++i) {
        if (m_tickets.Data()[i].state == AsyncTicketState::Pending) {
            ++count;
        }
    }
    return count;
}

} // namespace nova::scene
