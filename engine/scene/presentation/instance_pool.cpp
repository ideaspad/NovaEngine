#include "instance_pool.hpp"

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

uint32_t PrefabInstancePool::FindBucketIndex(const PoolBucketKey& key) const noexcept {
    for (uint32_t i = 0; i < static_cast<uint32_t>(m_buckets.Size()); ++i) {
        if (m_buckets.Data()[i].key == key) {
            return i;
        }
    }
    return UINT32_MAX;
}

void PrefabInstancePool::TryRecycleSlot(PoolSlot& slot) noexcept {
    if (slot.state == PoolSlotState::Retired) {
        return;
    }
    if (slot.state == PoolSlotState::DrainingTail) {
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
    if (scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "pool world mismatch");
    }
    if (!IsValidAssetGuid(assetGuid) || !maxSlots || prewarmCount > maxSlots) {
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
        (void)bucket.slots.TryPushBack(std::move(slot));
    }

    if (!GrowArrayChecked(m_buckets, m_buckets.Size() + 1u) || !m_buckets.TryPushBack(std::move(bucket))) {
        return Fail(ErrorCode::OutOfMemory, "pool buckets");
    }
    return key;
}

Result<PoolInstanceRef> PrefabInstancePool::AcquireFromBucket(PresentationScene& scene, uint32_t bucketIdx,
                                                              const PrefabTreeInstantiateOptions& options,
                                                              PrefabTreeDiagnostic* outDiag) noexcept {
    if (scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "world mismatch");
    }
    if (bucketIdx >= m_buckets.Size()) {
        return Fail(ErrorCode::NotFound, "pool bucket");
    }
    Bucket& bucket = m_buckets.Data()[bucketIdx];

    uint32_t chosenSlot = UINT32_MAX;
    for (uint32_t i = 0; i < static_cast<uint32_t>(bucket.slots.Size()); ++i) {
        if (bucket.slots.Data()[i].state == PoolSlotState::Available) {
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

    if (needNewSlot) {
        chosenSlot = static_cast<uint32_t>(bucket.slots.Size());
        PoolSlot slot(m_alloc);
        slot.state = PoolSlotState::Available;
        slot.generation = 1u;
        slot.tailGeneration = 1u;
        (void)bucket.slots.TryPushBack(std::move(slot));
    }

    PoolSlot& slot = bucket.slots.Data()[chosenSlot];
    const bool reused = slot.hasBeenUsed;
    slot.hasBeenUsed = true;
    slot.state = PoolSlotState::Active;
    slot.runtimeState = {};
    slot.activeInstanceId = inst.Value().instanceId;
    slot.instance = std::move(inst.Value());

    ++bucket.totalAcquisitions;
    if (reused) {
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
    if (key.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world pool acquire");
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
    if (!m_session || key.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "async request world mismatch");
    }
    if (key.catalogEpoch != m_catalogEpoch) {
        return Fail(ErrorCode::StaleLease, "stale catalog epoch");
    }
    const uint32_t bucketIdx = FindBucketIndex(key);
    if (bucketIdx == UINT32_MAX) {
        return Fail(ErrorCode::NotFound, "pool bucket not found");
    }
    if (!parentIsRoot) {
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
    if (!GrowArrayChecked(m_tickets, m_tickets.Size() + 1u)) {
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

    (void)m_tickets.TryPushBack(TicketRecord{ticket, AsyncTicketState::Pending});
    ++m_nextRequestId;
    return ticket;
}

Result<void> PrefabInstancePool::CancelAsync(const AsyncInstantiateTicket& ticket) noexcept {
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
    if (ref.world != m_worldKey || scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world pool release");
    }
    if (ref.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket index");
    }
    Bucket& bucket = m_buckets.Data()[ref.bucketIndex];
    if (ref.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid slot index");
    }
    PoolSlot& slot = bucket.slots.Data()[ref.slotIndex];
    if (slot.state != PoolSlotState::Active || slot.generation != ref.generation ||
        slot.activeInstanceId != ref.instanceId) {
        return Fail(ErrorCode::StaleLease, "stale pool instance release");
    }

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
    if (slot.generation >= m_maxSlotGeneration) {
        slot.state = PoolSlotState::Retired;
    } else {
        ++slot.generation;
    }
    slot.activeInstanceId = 0u;
    slot.runtimeState = {};
    slot.instance = PrefabTreeInstance(m_alloc);

    if (slot.state == PoolSlotState::Retired) {
        return {};
    }

    slot.waitFenceToken = pendingFenceToken;
    if (tailPolicy == ReleaseTailPolicy::DetachTail) {
        slot.state = PoolSlotState::DrainingTail;
        if (outTailLease) {
            *outTailLease = TailLeaseRef{m_worldKey, ref.bucketIndex, ref.slotIndex, slot.tailGeneration,
                                         detachedTransform};
        }
        return {};
    }

    slot.state = PoolSlotState::WaitingFence;
    TryRecycleSlot(slot);
    return {};
}

Result<void> PrefabInstancePool::CompleteTail(TailLeaseRef lease) noexcept {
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
    PoolSlot& slot = bucket.slots.Data()[lease.slotIndex];
    if (slot.state != PoolSlotState::DrainingTail || slot.tailGeneration != lease.tailGeneration) {
        return Fail(ErrorCode::StaleLease, "stale tail lease");
    }
    if (slot.tailGeneration == UINT32_MAX) {
        slot.tailGeneration = 1u;
    } else {
        ++slot.tailGeneration;
    }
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
    if (ref.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world instance resolve");
    }
    if (ref.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket");
    }
    const Bucket& bucket = m_buckets.Data()[ref.bucketIndex];
    if (ref.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid slot");
    }
    const PoolSlot& slot = bucket.slots.Data()[ref.slotIndex];
    if (slot.state != PoolSlotState::Active || slot.generation != ref.generation ||
        slot.activeInstanceId != ref.instanceId) {
        return Fail(ErrorCode::StaleLease, "stale pool instance");
    }
    return &slot.instance;
}

Result<PoolInstanceState*> PrefabInstancePool::ResolveStateMutable(PoolInstanceRef ref) noexcept {
    if (ref.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world state resolve");
    }
    if (ref.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket");
    }
    Bucket& bucket = m_buckets.Data()[ref.bucketIndex];
    if (ref.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid slot");
    }
    PoolSlot& slot = bucket.slots.Data()[ref.slotIndex];
    if (slot.state != PoolSlotState::Active || slot.generation != ref.generation ||
        slot.activeInstanceId != ref.instanceId) {
        return Fail(ErrorCode::StaleLease, "stale pool instance");
    }
    return &slot.runtimeState;
}

Result<PoolInstanceState> PrefabInstancePool::ReadState(PoolInstanceRef ref) const noexcept {
    if (ref.world != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "cross-world state read");
    }
    if (ref.bucketIndex >= m_buckets.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid bucket");
    }
    const Bucket& bucket = m_buckets.Data()[ref.bucketIndex];
    if (ref.slotIndex >= bucket.slots.Size()) {
        return Fail(ErrorCode::InvalidHandle, "invalid slot");
    }
    const PoolSlot& slot = bucket.slots.Data()[ref.slotIndex];
    if (slot.state != PoolSlotState::Active || slot.generation != ref.generation ||
        slot.activeInstanceId != ref.instanceId) {
        return Fail(ErrorCode::StaleLease, "stale pool instance");
    }
    return slot.runtimeState;
}

Result<void> PrefabInstancePool::DeliverCallback(PoolInstanceRef ref, double deltaTime,
                                                 uint32_t materialTag) noexcept {
    Result<PoolInstanceState*> st = ResolveStateMutable(ref);
    if (!st) {
        return st.GetError();
    }
    st.Value()->playbackTime += deltaTime;
    st.Value()->materialOverrideTag = materialTag;
    ++st.Value()->callbackCount;
    return {};
}

Result<PoolBucketKey> PrefabInstancePool::HotReplace(const PresentationScene& scene, AssetGUID assetGuid,
                                                     uint64_t newContentDigest, uint32_t layoutVersion,
                                                     const PrefabTree& candidateTree, uint32_t prewarmCount,
                                                     uint32_t maxSlots, PrefabTreeDiagnostic* outDiag) noexcept {
    if (scene.World() != m_worldKey) {
        return Fail(ErrorCode::CrossContext, "hot replace world mismatch");
    }
    if (!IsValidAssetGuid(assetGuid) || !maxSlots || prewarmCount > maxSlots) {
        return Fail(ErrorCode::InvalidArgument, "hot replace params");
    }
    // Validate candidate BEFORE advancing catalogEpoch or modifying any active bucket.
    Result<void> valid = ValidatePrefabTree(candidateTree, scene.Registry(), outDiag);
    if (!valid) {
        return valid.GetError();
    }
    Result<PrefabTree> clonedPlan = candidateTree.Clone(m_alloc);
    if (!clonedPlan) {
        return clonedPlan.GetError();
    }
    clonedPlan.Value().rootAssetGuid = assetGuid;

    if (m_catalogEpoch == UINT64_MAX) {
        return Fail(ErrorCode::Overflow, "catalog epoch overflow");
    }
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
        (void)bucket.slots.TryPushBack(std::move(slot));
    }
    if (!GrowArrayChecked(m_buckets, m_buckets.Size() + 1u) || !m_buckets.TryPushBack(std::move(bucket))) {
        return Fail(ErrorCode::OutOfMemory, "hot replace bucket");
    }

    // Commit epoch advance ONLY after candidate bucket is fully built.
    m_catalogEpoch = nextEpoch;
    return newKey;
}

Result<PoolBucketStats> PrefabInstancePool::BucketStats(const PoolBucketKey& key) const noexcept {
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
