#include "render_texture_pool.hpp"

#include <cstring>

namespace nova::presentation::targets {

namespace {

constexpr const char* kPoolSource = "Targets.RenderTexturePool";

[[nodiscard]] inline Error MakeError(ErrorCode code, const char* message) noexcept {
    return Error{code, StringView(kPoolSource), StringView(message), 0};
}

} // namespace

// ---- FenceCompletionState ---------------------------------------------------

void FenceCompletionState::ResetForNewEpoch(uint32_t newEpoch) noexcept {
    m_currentEpoch = newEpoch;
    for (size_t i = 0; i < kMaxTrackedQueues; ++i) {
        m_queues[i] = QueueProgress{};
    }
}

void FenceCompletionState::MarkQueueCompleted(uint32_t deviceEpoch, uint32_t queueId,
                                              uint64_t completedValue) noexcept {
    if (deviceEpoch == 0u || deviceEpoch != m_currentEpoch) {
        return;
    }
    QueueProgress* freeSlot = nullptr;
    for (size_t i = 0; i < kMaxTrackedQueues; ++i) {
        if (m_queues[i].occupied && m_queues[i].queueId == queueId) {
            if (completedValue > m_queues[i].completedValue) {
                m_queues[i].completedValue = completedValue;
            }
            return;
        }
        if (!m_queues[i].occupied && freeSlot == nullptr) {
            freeSlot = &m_queues[i];
        }
    }
    if (freeSlot != nullptr) {
        freeSlot->occupied = true;
        freeSlot->queueId = queueId;
        freeSlot->completedValue = completedValue;
    }
}

bool FenceCompletionState::IsComplete(SubmissionFenceToken token) const noexcept {
    if (!token.IsValid()) {
        return token.deviceEpoch == 0u && token.value == 0u;
    }
    if (token.deviceEpoch != m_currentEpoch) {
        // Cross-epoch fence tokens NEVER complete under a different device epoch.
        return false;
    }
    for (size_t i = 0; i < kMaxTrackedQueues; ++i) {
        if (m_queues[i].occupied && m_queues[i].queueId == token.queueId) {
            return m_queues[i].completedValue >= token.value;
        }
    }
    return false;
}

// ---- RenderTexturePool ------------------------------------------------------

Result<void> RenderTexturePool::Initialize(const RenderTexturePoolConfig& config,
                                           const TargetDeviceCapabilities& caps) noexcept {
    if (config.maxLogicalTargets == 0u || config.maxLogicalTargets > kMaxLogicalSlots ||
        config.maxPhysicalSlots == 0u || config.maxPhysicalSlots > kMaxPhysicalSlots ||
        config.maxInFlightReadbacks > kMaxReadbackTickets || config.initialDeviceEpoch == 0u) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidArgument, "invalid RenderTexturePoolConfig limits"));
    }
    m_config = config;
    m_caps = caps;
    m_deviceEpoch = config.initialDeviceEpoch;
    m_surfaceSuspended = false;
    m_injectNextAllocOom = false;

    m_nextPhysicalAllocId = 1u;
    m_nextLeaseId = 1u;
    m_nextBindingSeq = 1u;
    m_nextRequestSeq = 1u;
    m_lruCounter = 1u;

    m_residentBytes = 0u;
    m_peakResidentBytes = 0u;
    m_stagingBytesInUse = 0u;
    m_peakStagingBytes = 0u;
    m_pendingDeliveryBytes = 0u;
    m_peakInFlightReadbacks = 0u;
    m_poolHitCount = 0u;
    m_poolMissCount = 0u;
    m_rejectedAcquireCount = 0u;
    m_canceledReadbackCount = 0u;
    m_deliveredReadbackCount = 0u;
    m_firstError = ErrorCode::Ok;
    m_firstErrorFrameAttempt = 0u;

    for (size_t i = 0; i < kMaxLogicalSlots; ++i) {
        m_logicalSlots[i] = LogicalSlot{};
        m_logicalSlots[i].slotId = static_cast<uint32_t>(i + 1u);
    }
    for (size_t i = 0; i < kMaxPhysicalSlots; ++i) {
        m_physicalSlots[i] = PhysicalSlot{};
        m_physicalSlots[i].slotIndex = static_cast<uint32_t>(i);
    }
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        m_leases[i] = LeaseEntry{};
    }
    for (size_t i = 0; i < kMaxReadbackTickets; ++i) {
        m_readbacks[i] = ReadbackTicket{};
    }

    m_initialized = true;
    return Result<void>::Success();
}

void RenderTexturePool::RecordFirstError(ErrorCode code, uint64_t frameAttempt) noexcept {
    if (m_firstError == ErrorCode::Ok && code != ErrorCode::Ok) {
        m_firstError = code;
        m_firstErrorFrameAttempt = frameAttempt;
    }
}

Result<RenderTexturePool::LogicalSlot*> RenderTexturePool::ResolveLogicalMutable(uint64_t worldKey,
                                                                                 LogicalTargetHandle handle) noexcept {
    if (!m_initialized) {
        return Result<LogicalSlot*>::Failure(MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized"));
    }
    if (worldKey == 0u) {
        return Result<LogicalSlot*>::Failure(MakeError(ErrorCode::InvalidArgument, "worldKey must be non-zero"));
    }
    if (!handle.IsValid() || handle.slot == 0u || handle.slot > m_config.maxLogicalTargets) {
        return Result<LogicalSlot*>::Failure(MakeError(ErrorCode::InvalidHandle, "invalid LogicalTargetHandle"));
    }
    LogicalSlot& slot = m_logicalSlots[handle.slot - 1u];
    if (!slot.occupied || slot.generation != handle.generation) {
        return Result<LogicalSlot*>::Failure(
            MakeError(ErrorCode::InvalidHandle, "target handle destroyed or generation mismatch"));
    }
    if (slot.worldKey != worldKey || handle.worldKey != worldKey) {
        return Result<LogicalSlot*>::Failure(
            MakeError(ErrorCode::CrossContext, "cross-world access to RenderTexture handle rejected"));
    }
    return Result<LogicalSlot*>::Success(&slot);
}

Result<const RenderTexturePool::LogicalSlot*> RenderTexturePool::ResolveLogicalConst(
    uint64_t worldKey, LogicalTargetHandle handle) const noexcept {
    if (!m_initialized) {
        return Result<const LogicalSlot*>::Failure(
            MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized"));
    }
    if (worldKey == 0u) {
        return Result<const LogicalSlot*>::Failure(MakeError(ErrorCode::InvalidArgument, "worldKey must be non-zero"));
    }
    if (!handle.IsValid() || handle.slot == 0u || handle.slot > m_config.maxLogicalTargets) {
        return Result<const LogicalSlot*>::Failure(MakeError(ErrorCode::InvalidHandle, "invalid LogicalTargetHandle"));
    }
    const LogicalSlot& slot = m_logicalSlots[handle.slot - 1u];
    if (!slot.occupied || slot.generation != handle.generation) {
        return Result<const LogicalSlot*>::Failure(
            MakeError(ErrorCode::InvalidHandle, "target handle destroyed or generation mismatch"));
    }
    if (slot.worldKey != worldKey || handle.worldKey != worldKey) {
        return Result<const LogicalSlot*>::Failure(
            MakeError(ErrorCode::CrossContext, "cross-world access to RenderTexture handle rejected"));
    }
    return Result<const LogicalSlot*>::Success(&slot);
}

RenderTexturePool::PhysicalSlot* RenderTexturePool::FindPhysicalById(PhysicalAllocationId allocId) noexcept {
    if (!allocId.IsValid()) {
        return nullptr;
    }
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        if (m_physicalSlots[i].allocated && m_physicalSlots[i].allocId == allocId) {
            return &m_physicalSlots[i];
        }
    }
    return nullptr;
}

const RenderTexturePool::PhysicalSlot* RenderTexturePool::FindPhysicalById(PhysicalAllocationId allocId) const noexcept {
    if (!allocId.IsValid()) {
        return nullptr;
    }
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        if (m_physicalSlots[i].allocated && m_physicalSlots[i].allocId == allocId) {
            return &m_physicalSlots[i];
        }
    }
    return nullptr;
}

bool RenderTexturePool::CanRecordQueue(const PhysicalSlot& slot, uint32_t queueId) noexcept {
    if (slot.retireTokenCount < kMaxQueuesPerSlot) {
        return true;
    }
    for (uint32_t i = 0u; i < slot.retireTokenCount; ++i) {
        if (slot.retireTokens[i].queueId == queueId) {
            return true;
        }
    }
    return false;
}

void RenderTexturePool::RecordRetireToken(PhysicalSlot& slot, SubmissionFenceToken token) noexcept {
    if (!token.IsValid() || token.deviceEpoch != slot.deviceEpoch) {
        return;
    }
    for (uint32_t i = 0; i < slot.retireTokenCount; ++i) {
        if (slot.retireTokens[i].queueId == token.queueId) {
            if (token.value > slot.retireTokens[i].value) {
                slot.retireTokens[i].value = token.value;
            }
            return;
        }
    }
    if (slot.retireTokenCount < kMaxQueuesPerSlot) {
        slot.retireTokens[slot.retireTokenCount++] = token;
    }
}

bool RenderTexturePool::AreSlotFencesComplete(const PhysicalSlot& slot,
                                              const FenceCompletionState& fences) const noexcept {
    for (uint32_t i = 0; i < slot.retireTokenCount; ++i) {
        if (!fences.IsComplete(slot.retireTokens[i])) {
            return false;
        }
    }
    return true;
}

void RenderTexturePool::TryTransitionRetiringSlot(PhysicalSlot& slot, const FenceCompletionState* fences) noexcept {
    if (!slot.allocated || slot.state != PhysicalSlotState::Retiring) {
        return;
    }
    if (slot.activeLeaseCount > 0u) {
        return;
    }
    // If slot belongs to an older lost device epoch, it can never enter the new epoch's reusable pool:
    // reclaim it straight to Free once leases drop.
    if (slot.deviceEpoch != m_deviceEpoch) {
        if (m_residentBytes >= slot.byteSize) {
            m_residentBytes -= slot.byteSize;
        } else {
            m_residentBytes = 0u;
        }
        const uint32_t idx = slot.slotIndex;
        slot = PhysicalSlot{};
        slot.slotIndex = idx;
        return;
    }
    if (slot.retireTokenCount > 0u) {
        if (fences == nullptr || !AreSlotFencesComplete(slot, *fences)) {
            return;
        }
    }
    slot.retireTokenCount = 0u;
    slot.state = PhysicalSlotState::IdleReusable;
    slot.lastUsedOrder = m_lruCounter++;
}

void RenderTexturePool::EvictLruIdleSlotsIfNeeded(uint64_t neededBytes) noexcept {
    while (neededBytes > (m_config.maxResidentBytes - m_residentBytes)) {
        // Evict oldest IdleReusable slot; stable slotIndex breaks ties (camera-target.md §6).
        uint32_t bestIdx = UINT32_MAX;
        uint64_t oldestOrder = UINT64_MAX;
        for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
            const PhysicalSlot& s = m_physicalSlots[i];
            if (!s.allocated || s.state != PhysicalSlotState::IdleReusable || s.activeLeaseCount > 0u) {
                continue;
            }
            if (bestIdx == UINT32_MAX || s.lastUsedOrder < oldestOrder ||
                (s.lastUsedOrder == oldestOrder && s.slotIndex < bestIdx)) {
                bestIdx = i;
                oldestOrder = s.lastUsedOrder;
            }
        }
        if (bestIdx == UINT32_MAX) {
            break;
        }
        PhysicalSlot& victim = m_physicalSlots[bestIdx];
        if (m_residentBytes >= victim.byteSize) {
            m_residentBytes -= victim.byteSize;
        } else {
            m_residentBytes = 0u;
        }
        victim = PhysicalSlot{};
        victim.slotIndex = bestIdx;
    }
}

Result<uint32_t> RenderTexturePool::AllocateOrReusePhysicalSlot(const RenderTextureDesc& desc, bool isTransient,
                                                                PhysicalSlotState targetState,
                                                                const FenceCompletionState* fences,
                                                                uint64_t frameAttempt) noexcept {
    const Result<void> valid = ValidateRenderTextureDesc(desc, m_caps);
    if (valid.IsErr()) {
        ++m_rejectedAcquireCount;
        RecordFirstError(valid.Code(), frameAttempt);
        return Result<uint32_t>::Failure(valid.GetError());
    }
    const Result<uint64_t> bytesRes = ComputeTargetTotalBytesChecked(desc);
    if (bytesRes.IsErr()) {
        ++m_rejectedAcquireCount;
        RecordFirstError(bytesRes.Code(), frameAttempt);
        return Result<uint32_t>::Failure(bytesRes.GetError());
    }
    const uint64_t neededBytes = bytesRes.Value();

    // First transition any retiring slots whose fences have now completed.
    if (fences != nullptr) {
        for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
            TryTransitionRetiringSlot(m_physicalSlots[i], fences);
        }
    }

    // 1. Try exact reuse from IdleReusable in current deviceEpoch (matching layout + exact usage!).
    // Pick LRU match with stable slotIndex tie-break.
    uint32_t reuseIdx = UINT32_MAX;
    uint64_t bestOrder = UINT64_MAX;
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        const PhysicalSlot& s = m_physicalSlots[i];
        if (!s.allocated || s.state != PhysicalSlotState::IdleReusable || s.activeLeaseCount > 0u) {
            continue;
        }
        if (s.deviceEpoch != m_deviceEpoch) {
            continue;
        }
        if (!s.desc.MatchesPhysicalLayout(desc)) {
            continue;
        }
        if (reuseIdx == UINT32_MAX || s.lastUsedOrder < bestOrder ||
            (s.lastUsedOrder == bestOrder && s.slotIndex < reuseIdx)) {
            reuseIdx = i;
            bestOrder = s.lastUsedOrder;
        }
    }

    if (reuseIdx != UINT32_MAX) {
        PhysicalSlot& reused = m_physicalSlots[reuseIdx];
        reused.state = targetState;
        reused.isTransient = isTransient;
        reused.lastUsedOrder = m_lruCounter++;
        ++m_poolHitCount;
        return Result<uint32_t>::Success(reuseIdx);
    }

    // 2. Need fresh physical allocation. Check injected OOM fault first (before modifying existing pool).
    if (m_injectNextAllocOom) {
        m_injectNextAllocOom = false;
        ++m_rejectedAcquireCount;
        RecordFirstError(ErrorCode::OutOfMemory, frameAttempt);
        return Result<uint32_t>::Failure(MakeError(ErrorCode::OutOfMemory, "injected device OutOfMemory on allocation"));
    }

    // Evict LRU idle slots if needed for byte budget or slot availability.
    if (neededBytes > m_config.maxResidentBytes) {
        ++m_rejectedAcquireCount;
        RecordFirstError(ErrorCode::OutOfCapacity, frameAttempt);
        return Result<uint32_t>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "RenderTexture size exceeds pool maxResidentBytes"));
    }
    EvictLruIdleSlotsIfNeeded(neededBytes);

    if (neededBytes > (m_config.maxResidentBytes - m_residentBytes)) {
        ++m_rejectedAcquireCount;
        RecordFirstError(ErrorCode::OutOfCapacity, frameAttempt);
        return Result<uint32_t>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "RenderTexture pool byte budget exhausted by active/retiring targets"));
    }

    // Find a Free physical slot; if none free, try evicting one LRU IdleReusable slot.
    uint32_t freeIdx = UINT32_MAX;
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        if (!m_physicalSlots[i].allocated) {
            freeIdx = i;
            break;
        }
    }
    if (freeIdx == UINT32_MAX) {
        uint32_t evictIdx = UINT32_MAX;
        uint64_t oldestOrder = UINT64_MAX;
        for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
            const PhysicalSlot& s = m_physicalSlots[i];
            if (s.allocated && s.state == PhysicalSlotState::IdleReusable && s.activeLeaseCount == 0u) {
                if (evictIdx == UINT32_MAX || s.lastUsedOrder < oldestOrder ||
                    (s.lastUsedOrder == oldestOrder && s.slotIndex < evictIdx)) {
                    evictIdx = i;
                    oldestOrder = s.lastUsedOrder;
                }
            }
        }
        if (evictIdx == UINT32_MAX) {
            ++m_rejectedAcquireCount;
            RecordFirstError(ErrorCode::OutOfCapacity, frameAttempt);
            return Result<uint32_t>::Failure(
                MakeError(ErrorCode::OutOfCapacity, "RenderTexture physical pool full (no free or reusable slots)"));
        }
        PhysicalSlot& victim = m_physicalSlots[evictIdx];
        if (m_residentBytes >= victim.byteSize) {
            m_residentBytes -= victim.byteSize;
        } else {
            m_residentBytes = 0u;
        }
        victim = PhysicalSlot{};
        victim.slotIndex = evictIdx;
        freeIdx = evictIdx;
    }

    PhysicalSlot& slot = m_physicalSlots[freeIdx];
    slot.allocated = true;
    slot.slotIndex = freeIdx;
    slot.allocId = PhysicalAllocationId{m_nextPhysicalAllocId++};
    slot.deviceEpoch = m_deviceEpoch;
    slot.desc = desc;
    slot.byteSize = neededBytes;
    slot.state = targetState;
    slot.activeLeaseCount = 0u;
    slot.isTransient = isTransient;
    slot.retireTokenCount = 0u;
    slot.lastUsedOrder = m_lruCounter++;

    m_residentBytes += neededBytes;
    if (m_residentBytes > m_peakResidentBytes) {
        m_peakResidentBytes = m_residentBytes;
    }
    ++m_poolMissCount;
    return Result<uint32_t>::Success(freeIdx);
}

Result<TargetCommandReceipt> RenderTexturePool::CreateTarget(uint64_t worldKey, const RenderTextureDesc& desc,
                                                             uint64_t commandSeq) noexcept {
    if (!m_initialized) {
        return Result<TargetCommandReceipt>::Failure(
            MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized"));
    }
    if (worldKey == 0u) {
        return Result<TargetCommandReceipt>::Failure(MakeError(ErrorCode::InvalidArgument, "worldKey must be non-zero"));
    }
    const Result<void> valid = ValidateRenderTextureDesc(desc, m_caps);
    if (valid.IsErr()) {
        RecordFirstError(valid.Code(), 0u);
        return Result<TargetCommandReceipt>::Failure(valid.GetError());
    }

    // Check byte budget sanity (creation checks limits/overflow; physical allocation happens on candidate write).
    const Result<uint64_t> bytesRes = ComputeTargetTotalBytesChecked(desc);
    if (bytesRes.IsErr()) {
        RecordFirstError(bytesRes.Code(), 0u);
        return Result<TargetCommandReceipt>::Failure(bytesRes.GetError());
    }
    if (bytesRes.Value() > m_config.maxResidentBytes) {
        RecordFirstError(ErrorCode::OutOfCapacity, 0u);
        return Result<TargetCommandReceipt>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "requested RenderTexture exceeds pool byte budget"));
    }

    LogicalSlot* freeSlot = nullptr;
    for (uint32_t i = 0; i < m_config.maxLogicalTargets; ++i) {
        if (!m_logicalSlots[i].occupied && !m_logicalSlots[i].retiredForever) {
            freeSlot = &m_logicalSlots[i];
            break;
        }
    }
    if (freeSlot == nullptr) {
        RecordFirstError(ErrorCode::OutOfCapacity, 0u);
        return Result<TargetCommandReceipt>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "no available logical RenderTexture slots"));
    }

    // Generation starts at 1 and increments before every reuse; retire permanently on exhaustion.
    if (freeSlot->generation == UINT32_MAX) {
        freeSlot->retiredForever = true;
        RecordFirstError(ErrorCode::Overflow, 0u);
        return Result<TargetCommandReceipt>::Failure(MakeError(ErrorCode::Overflow, "logical slot generation exhausted"));
    }
    const uint32_t nextGen = freeSlot->generation + 1u;

    freeSlot->occupied = true;
    freeSlot->generation = nextGen;
    freeSlot->worldKey = worldKey;
    freeSlot->publishedDesc = desc;
    freeSlot->candidateDesc = desc;
    freeSlot->descRevision = 0u;
    freeSlot->bindingSeq = m_nextBindingSeq++;
    freeSlot->nextContentVersion = 1u;
    freeSlot->published = TargetVersionIdentity{};
    freeSlot->candidate = TargetVersionIdentity{};
    freeSlot->historyFront = TargetVersionIdentity{};
    freeSlot->hasCandidate = false;
    freeSlot->candidateFrameAttempt = 0u;

    const LogicalTargetHandle handle{worldKey, freeSlot->slotId, freeSlot->generation};
    freeSlot->published.handle = handle;
    freeSlot->published.valid = false; // Addressable only; not readable until first PublishCandidate!

    TargetCommandReceipt receipt{};
    receipt.commandSeq = commandSeq;
    receipt.handle = handle;
    receipt.descRevision = 0u;
    receipt.bindingSeq = freeSlot->bindingSeq;
    receipt.contentVersion = 0u;
    receipt.readable = false;
    return Result<TargetCommandReceipt>::Success(receipt);
}

Result<TargetCommandReceipt> RenderTexturePool::BeginCandidateWrite(uint64_t worldKey, LogicalTargetHandle handle,
                                                                    uint64_t frameAttempt,
                                                                    const RenderTextureDesc* optionalNewDesc,
                                                                    const FenceCompletionState* fences) noexcept {
    const Result<LogicalSlot*> slotRes = ResolveLogicalMutable(worldKey, handle);
    if (slotRes.IsErr()) {
        RecordFirstError(slotRes.Code(), frameAttempt);
        return Result<TargetCommandReceipt>::Failure(slotRes.GetError());
    }
    LogicalSlot& logical = *slotRes.Value();

    const RenderTextureDesc targetDesc = (optionalNewDesc != nullptr) ? *optionalNewDesc : logical.publishedDesc;
    const Result<void> descValid = ValidateRenderTextureDesc(targetDesc, m_caps);
    if (descValid.IsErr()) {
        RecordFirstError(descValid.Code(), frameAttempt);
        return Result<TargetCommandReceipt>::Failure(descValid.GetError());
    }

    // If a previous uncommitted candidate existed, retire it cleanly first.
    if (logical.hasCandidate && logical.candidate.physicalAllocId.IsValid()) {
        PhysicalSlot* oldCand = FindPhysicalById(logical.candidate.physicalAllocId);
        if (oldCand != nullptr && oldCand->state == PhysicalSlotState::ActiveCandidate) {
            oldCand->state = PhysicalSlotState::Retiring;
            TryTransitionRetiringSlot(*oldCand, fences);
        }
        logical.hasCandidate = false;
        logical.candidate = TargetVersionIdentity{};
    }

    const bool isResize = (optionalNewDesc != nullptr) && !logical.publishedDesc.MatchesPhysicalLayout(targetDesc);

    // Assign monotonic contentVersion BEFORE allocation so failed attempts leave a version hole (camera-target.md §4, §5.1).
    const uint64_t candidateContentVer = logical.nextContentVersion++;

    // Allocate an independent physical candidate slot (published physical slot stays untouched on failure!).
    const Result<uint32_t> physIdxRes =
        AllocateOrReusePhysicalSlot(targetDesc, false, PhysicalSlotState::ActiveCandidate, fences, frameAttempt);
    if (physIdxRes.IsErr()) {
        return Result<TargetCommandReceipt>::Failure(physIdxRes.GetError());
    }

    const PhysicalSlot& phys = m_physicalSlots[physIdxRes.Value()];
    const uint64_t candBindingSeq = isResize ? m_nextBindingSeq++ : logical.bindingSeq;

    TargetVersionIdentity candId{};
    candId.handle = handle;
    candId.descRevision = isResize ? (logical.descRevision + 1u) : (logical.descRevision == 0u ? 1u : logical.descRevision);
    candId.bindingSeq = candBindingSeq;
    candId.contentVersion = candidateContentVer;
    candId.deviceEpoch = m_deviceEpoch;
    candId.physicalAllocId = phys.allocId;
    candId.viewRange = SubresourceRange{0u, targetDesc.mipLevels, 0u, targetDesc.arrayLayers, SubresourceAspect::Color};
    candId.width = targetDesc.width;
    candId.height = targetDesc.height;
    candId.valid = true;

    // For HistoryDoubleBuffered on first frame with no historyFront yet, allocate a cleared transparent-black front slot.
    if (targetDesc.retention == TargetRetentionPolicy::HistoryDoubleBuffered && !logical.historyFront.valid) {
        const Result<uint32_t> frontIdxRes =
            AllocateOrReusePhysicalSlot(targetDesc, false, PhysicalSlotState::ActivePublished, fences, frameAttempt);
        if (frontIdxRes.IsErr()) {
            // Roll back candidate physical allocation atomically!
            PhysicalSlot& candSlot = m_physicalSlots[physIdxRes.Value()];
            candSlot.state = PhysicalSlotState::Retiring;
            TryTransitionRetiringSlot(candSlot, fences);
            return Result<TargetCommandReceipt>::Failure(frontIdxRes.GetError());
        }
        const PhysicalSlot& frontPhys = m_physicalSlots[frontIdxRes.Value()];
        logical.historyFront = candId;
        logical.historyFront.contentVersion = 0u; // Initial transparent-black frame 0
        logical.historyFront.physicalAllocId = frontPhys.allocId;
        logical.historyFront.valid = true;
    }

    logical.candidateDesc = targetDesc;
    logical.candidate = candId;
    logical.hasCandidate = true;
    logical.candidateFrameAttempt = frameAttempt;

    TargetCommandReceipt receipt{};
    receipt.handle = handle;
    receipt.descRevision = candId.descRevision;
    receipt.bindingSeq = candId.bindingSeq;
    receipt.contentVersion = candId.contentVersion;
    receipt.physicalAllocId = candId.physicalAllocId;
    receipt.readable = false;
    return Result<TargetCommandReceipt>::Success(receipt);
}

Result<TargetCommandReceipt> RenderTexturePool::PublishCandidate(uint64_t worldKey, LogicalTargetHandle handle,
                                                                 uint64_t frameAttempt,
                                                                 SubmissionFenceToken submitToken, bool presentedOk,
                                                                 const FenceCompletionState* fences) noexcept {
    const Result<LogicalSlot*> slotRes = ResolveLogicalMutable(worldKey, handle);
    if (slotRes.IsErr()) {
        RecordFirstError(slotRes.Code(), frameAttempt);
        return Result<TargetCommandReceipt>::Failure(slotRes.GetError());
    }
    LogicalSlot& logical = *slotRes.Value();
    if (!logical.hasCandidate || !logical.candidate.valid) {
        return Result<TargetCommandReceipt>::Failure(
            MakeError(ErrorCode::InvalidState, "no pending candidate write to publish"));
    }
    if (logical.candidateFrameAttempt != frameAttempt) {
        return Result<TargetCommandReceipt>::Failure(
            MakeError(ErrorCode::StaleLease, "candidate belongs to another frame attempt"));
    }

    PhysicalSlot* candPhys = FindPhysicalById(logical.candidate.physicalAllocId);
    if (candPhys == nullptr) {
        logical.hasCandidate = false;
        logical.candidate = TargetVersionIdentity{};
        return Result<TargetCommandReceipt>::Failure(
            MakeError(ErrorCode::InvalidState, "candidate physical allocation missing"));
    }

    if (!presentedOk) {
        // Present or partial submit failure: NEVER publish candidate, NEVER swap history,
        // keep existing published version readable, retire failed candidate with submitToken.
        candPhys->state = PhysicalSlotState::Retiring;
        RecordRetireToken(*candPhys, submitToken);
        TryTransitionRetiringSlot(*candPhys, fences);

        logical.hasCandidate = false;
        logical.candidate = TargetVersionIdentity{};

        TargetCommandReceipt receipt{};
        receipt.handle = handle;
        receipt.descRevision = logical.descRevision;
        receipt.bindingSeq = logical.bindingSeq;
        receipt.contentVersion = logical.published.valid ? logical.published.contentVersion : 0u;
        receipt.physicalAllocId = logical.published.physicalAllocId;
        receipt.readable = logical.published.valid;
        return Result<TargetCommandReceipt>::Success(receipt);
    }

    return Result<TargetCommandReceipt>::Success(CommitValidatedCandidate(logical, *candPhys, submitToken, fences));
}

Result<void> RenderTexturePool::PublishCandidateBatch(uint64_t worldKey, Span<const TargetPublishRequest> requests,
                                                       const FenceCompletionState* fences) noexcept {
    if (!m_initialized) {
        return MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized");
    }
    if (worldKey == 0u || (!requests.IsEmpty() && requests.Data() == nullptr)) {
        return MakeError(ErrorCode::InvalidArgument, "invalid target publication batch");
    }
    if (requests.Size() > m_config.maxLogicalTargets) {
        return MakeError(ErrorCode::OutOfCapacity, "target publication batch exceeds logical capacity");
    }
    if (fences != nullptr && fences->CurrentDeviceEpoch() != m_deviceEpoch) {
        return MakeError(ErrorCode::StaleLease, "publication fence tracker belongs to another device");
    }

    // All reservations already exist. Keep their addresses on the stack and do
    // not retire, cancel readbacks or modify any version until the last check.
    struct Pending {
        LogicalSlot* logical = nullptr;
        PhysicalSlot* physical = nullptr;
    };
    FixedArray<Pending, kMaxLogicalSlots> pending{};
    for (size_t i = 0u; i < requests.Size(); ++i) {
        const auto& req = requests[i];
        const auto resolved = ResolveLogicalMutable(worldKey, req.handle);
        if (resolved.IsErr()) {
            return resolved.GetError();
        }
        auto& logical = *resolved.Value();
        const auto& candidate = logical.candidate;
        if (!logical.hasCandidate || !candidate.valid) {
            return MakeError(ErrorCode::InvalidState, "no pending candidate write to publish");
        }
        if (logical.candidateFrameAttempt != req.frameAttempt || candidate.physicalAllocId != req.physicalAllocId ||
            candidate.contentVersion != req.contentVersion || candidate.deviceEpoch != m_deviceEpoch ||
            !req.submitToken.IsValid() || req.submitToken.deviceEpoch != m_deviceEpoch) {
            return MakeError(ErrorCode::StaleLease, "target publication candidate or submission expired");
        }
        auto* physical = FindPhysicalById(req.physicalAllocId);
        if (physical == nullptr || physical->state != PhysicalSlotState::ActiveCandidate ||
            physical->deviceEpoch != m_deviceEpoch) {
            return MakeError(ErrorCode::InvalidState, "target publication requires a live candidate");
        }
        for (size_t j = 0u; j < i; ++j) {
            if (pending[j].logical == &logical || pending[j].physical == physical) {
                return MakeError(ErrorCode::InvalidArgument, "duplicate target publication");
            }
        }
        if (!CanRecordQueue(*physical, req.submitToken.queueId)) {
            return MakeError(ErrorCode::OutOfCapacity, "candidate queue limit");
        }
        if (logical.candidateDesc.retention == TargetRetentionPolicy::HistoryDoubleBuffered) {
            const auto* front = FindPhysicalById(logical.historyFront.physicalAllocId);
            if (front == nullptr || front->state != PhysicalSlotState::ActivePublished ||
                front->deviceEpoch != m_deviceEpoch) {
                return MakeError(ErrorCode::InvalidState, "history front is not published");
            }
            if (!CanRecordQueue(*front, req.submitToken.queueId)) {
                return MakeError(ErrorCode::OutOfCapacity, "history reader queue limit");
            }
        }
        pending[i] = Pending{&logical, physical};
    }
    for (size_t i = 0u; i < requests.Size(); ++i) {
        CommitValidatedCandidate(*pending[i].logical, *pending[i].physical, requests[i].submitToken, fences);
    }
    return Result<void>::Success();
}

TargetCommandReceipt RenderTexturePool::CommitValidatedCandidate(LogicalSlot& logical, PhysicalSlot& physical,
                                                                 SubmissionFenceToken submitToken,
                                                                 const FenceCompletionState* fences) noexcept {
    const auto handle = logical.candidate.handle;
    const auto worldKey = logical.worldKey;
    const bool bindingChanged = (logical.candidate.bindingSeq != logical.bindingSeq);
    const uint64_t oldBindingSeq = logical.bindingSeq;
    const PhysicalAllocationId oldPublishedAlloc = logical.published.physicalAllocId;

    // Retire old published physical slot (or old historyFront for double-buffered swap).
    // Note: old slots already retain their own exact GPU write/read/readback fence tokens;
    // `submitToken` belongs to `candPhys` (the newly written candidate in this frame), except
    // for HistoryDoubleBuffered where this frame also sampled `oldFrontAlloc`.
    if (logical.candidateDesc.retention == TargetRetentionPolicy::HistoryDoubleBuffered) {
        const PhysicalAllocationId oldFrontAlloc = logical.historyFront.physicalAllocId;
        if (oldFrontAlloc.IsValid() && oldFrontAlloc != logical.candidate.physicalAllocId) {
            PhysicalSlot* oldFrontPhys = FindPhysicalById(oldFrontAlloc);
            if (oldFrontPhys != nullptr) {
                oldFrontPhys->state = PhysicalSlotState::Retiring;
                RecordRetireToken(*oldFrontPhys, submitToken);
                TryTransitionRetiringSlot(*oldFrontPhys, fences);
            }
        }
        if (oldPublishedAlloc.IsValid() && oldPublishedAlloc != oldFrontAlloc &&
            oldPublishedAlloc != logical.candidate.physicalAllocId) {
            PhysicalSlot* oldPubPhys = FindPhysicalById(oldPublishedAlloc);
            if (oldPubPhys != nullptr) {
                oldPubPhys->state = PhysicalSlotState::Retiring;
                TryTransitionRetiringSlot(*oldPubPhys, fences);
            }
        }
        logical.historyFront = logical.candidate;
    } else if (oldPublishedAlloc.IsValid() && oldPublishedAlloc != logical.candidate.physicalAllocId) {
        PhysicalSlot* oldPubPhys = FindPhysicalById(oldPublishedAlloc);
        if (oldPubPhys != nullptr) {
            oldPubPhys->state = PhysicalSlotState::Retiring;
            TryTransitionRetiringSlot(*oldPubPhys, fences);
        }
    }

    physical.state = PhysicalSlotState::ActivePublished;
    RecordRetireToken(physical, submitToken);
    physical.lastUsedOrder = m_lruCounter++;

    logical.publishedDesc = logical.candidateDesc;
    logical.descRevision = logical.candidate.descRevision;
    logical.bindingSeq = logical.candidate.bindingSeq;
    logical.published = logical.candidate;
    logical.hasCandidate = false;
    logical.candidate = TargetVersionIdentity{};

    // Cancel undelivered readbacks bound to the old bindingSeq when resized/rebound (camera-target.md §5.1 F42).
    if (bindingChanged && oldBindingSeq != 0u) {
        CancelReadbacksMatching(worldKey, handle, oldBindingSeq, false, 0u);
    }

    TargetCommandReceipt receipt{};
    receipt.handle = handle;
    receipt.descRevision = logical.descRevision;
    receipt.bindingSeq = logical.bindingSeq;
    receipt.contentVersion = logical.published.contentVersion;
    receipt.physicalAllocId = logical.published.physicalAllocId;
    receipt.readable = true;
    return receipt;
}

Result<void> RenderTexturePool::DestroyTarget(uint64_t worldKey, LogicalTargetHandle handle,
                                              SubmissionFenceToken lastUseToken) noexcept {
    const Result<LogicalSlot*> slotRes = ResolveLogicalMutable(worldKey, handle);
    if (slotRes.IsErr()) {
        return Result<void>::Failure(slotRes.GetError());
    }
    LogicalSlot& logical = *slotRes.Value();

    // Cancel all undelivered readback tickets bound to this logical handle (camera-target.md §5.1 F43).
    CancelReadbacksMatching(worldKey, handle, 0u, false, 0u);

    auto retireAlloc = [&](PhysicalAllocationId allocId) {
        PhysicalSlot* phys = FindPhysicalById(allocId);
        if (phys != nullptr) {
            phys->state = PhysicalSlotState::Retiring;
            RecordRetireToken(*phys, lastUseToken);
            TryTransitionRetiringSlot(*phys, nullptr);
        }
    };

    if (logical.published.physicalAllocId.IsValid()) {
        retireAlloc(logical.published.physicalAllocId);
    }
    if (logical.hasCandidate && logical.candidate.physicalAllocId.IsValid()) {
        retireAlloc(logical.candidate.physicalAllocId);
    }
    if (logical.historyFront.physicalAllocId.IsValid() &&
        logical.historyFront.physicalAllocId != logical.published.physicalAllocId) {
        retireAlloc(logical.historyFront.physicalAllocId);
    }

    // Immediately close logical handle lookup while preserving slot's monotonic generation counter!
    const uint32_t preservedSlotId = logical.slotId;
    const uint32_t preservedGen = logical.generation;
    const bool retiredForever = (preservedGen == UINT32_MAX);
    logical = LogicalSlot{};
    logical.slotId = preservedSlotId;
    logical.generation = preservedGen;
    logical.retiredForever = retiredForever;
    return Result<void>::Success();
}

void RenderTexturePool::DestroyWorld(uint64_t worldKey) noexcept {
    if (!m_initialized || worldKey == 0u) {
        return;
    }
    CancelReadbacksMatching(worldKey, LogicalTargetHandle{}, 0u, true, 0u);
    for (uint32_t i = 0; i < m_config.maxLogicalTargets; ++i) {
        if (m_logicalSlots[i].occupied && m_logicalSlots[i].worldKey == worldKey) {
            const LogicalTargetHandle handle{worldKey, m_logicalSlots[i].slotId, m_logicalSlots[i].generation};
            (void)DestroyTarget(worldKey, handle);
        }
    }
}

Result<TargetVersionIdentity> RenderTexturePool::QueryPublishedVersion(uint64_t worldKey,
                                                                       LogicalTargetHandle handle) const noexcept {
    const Result<const LogicalSlot*> slotRes = ResolveLogicalConst(worldKey, handle);
    if (slotRes.IsErr()) {
        return Result<TargetVersionIdentity>::Failure(slotRes.GetError());
    }
    const LogicalSlot& logical = *slotRes.Value();
    if (!logical.published.valid || logical.published.deviceEpoch != m_deviceEpoch) {
        return Result<TargetVersionIdentity>::Failure(
            MakeError(ErrorCode::InvalidState, "target has no valid published content yet"));
    }
    return Result<TargetVersionIdentity>::Success(logical.published);
}

Result<TargetVersionIdentity> RenderTexturePool::QueryCandidateVersion(uint64_t worldKey,
                                                                       LogicalTargetHandle handle) const noexcept {
    const Result<const LogicalSlot*> slotRes = ResolveLogicalConst(worldKey, handle);
    if (slotRes.IsErr()) {
        return Result<TargetVersionIdentity>::Failure(slotRes.GetError());
    }
    const LogicalSlot& logical = *slotRes.Value();
    if (!logical.hasCandidate || !logical.candidate.valid) {
        return Result<TargetVersionIdentity>::Failure(
            MakeError(ErrorCode::InvalidState, "target has no active candidate version"));
    }
    return Result<TargetVersionIdentity>::Success(logical.candidate);
}

Result<TargetVersionIdentity> RenderTexturePool::QueryHistoryFrontVersion(uint64_t worldKey,
                                                                          LogicalTargetHandle handle) const noexcept {
    const Result<const LogicalSlot*> slotRes = ResolveLogicalConst(worldKey, handle);
    if (slotRes.IsErr()) {
        return Result<TargetVersionIdentity>::Failure(slotRes.GetError());
    }
    const LogicalSlot& logical = *slotRes.Value();
    if (!logical.historyFront.valid || logical.historyFront.deviceEpoch != m_deviceEpoch) {
        return Result<TargetVersionIdentity>::Failure(
            MakeError(ErrorCode::InvalidState, "target has no valid history front buffer"));
    }
    return Result<TargetVersionIdentity>::Success(logical.historyFront);
}

Result<RenderTextureDesc> RenderTexturePool::QueryTargetDesc(uint64_t worldKey,
                                                             LogicalTargetHandle handle) const noexcept {
    const Result<const LogicalSlot*> slotRes = ResolveLogicalConst(worldKey, handle);
    if (slotRes.IsErr()) {
        return Result<RenderTextureDesc>::Failure(slotRes.GetError());
    }
    return Result<RenderTextureDesc>::Success(slotRes.Value()->publishedDesc);
}

// ---- Transient Pool Acquire/Release -----------------------------------------

Result<PhysicalAllocationId> RenderTexturePool::AcquireTransient(const RenderTextureDesc& desc,
                                                                 const FenceCompletionState& fences,
                                                                 uint64_t frameAttempt) noexcept {
    if (!m_initialized) {
        return Result<PhysicalAllocationId>::Failure(
            MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized"));
    }
    const Result<uint32_t> idxRes =
        AllocateOrReusePhysicalSlot(desc, true, PhysicalSlotState::ActiveCandidate, &fences, frameAttempt);
    if (idxRes.IsErr()) {
        return Result<PhysicalAllocationId>::Failure(idxRes.GetError());
    }
    return Result<PhysicalAllocationId>::Success(m_physicalSlots[idxRes.Value()].allocId);
}

Result<void> RenderTexturePool::ReleaseTransient(PhysicalAllocationId allocId,
                                                 SubmissionFenceToken retireToken) noexcept {
    PhysicalSlot* phys = FindPhysicalById(allocId);
    if (phys == nullptr || !phys->isTransient) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidHandle, "transient PhysicalAllocationId not found"));
    }
    phys->state = PhysicalSlotState::Retiring;
    RecordRetireToken(*phys, retireToken);
    TryTransitionRetiringSlot(*phys, nullptr);
    return Result<void>::Success();
}

// ---- Frame Leases -----------------------------------------------------------

Result<FrameLease> RenderTexturePool::AcquireLease(uint64_t worldKey, LogicalTargetHandle handle, uint64_t frameAttempt,
                                                   LeaseAccessKind access, bool bindCandidate) noexcept {
    const Result<LogicalSlot*> slotRes = ResolveLogicalMutable(worldKey, handle);
    if (slotRes.IsErr()) {
        return Result<FrameLease>::Failure(slotRes.GetError());
    }
    const LogicalSlot& logical = *slotRes.Value();
    const TargetVersionIdentity& version = bindCandidate ? logical.candidate : logical.published;
    if ((bindCandidate && !logical.hasCandidate) || !version.valid || version.deviceEpoch != m_deviceEpoch) {
        return Result<FrameLease>::Failure(
            MakeError(ErrorCode::InvalidState, "cannot acquire lease on target with no valid content version"));
    }

    PhysicalSlot* phys = FindPhysicalById(version.physicalAllocId);
    if (phys == nullptr) {
        return Result<FrameLease>::Failure(MakeError(ErrorCode::InvalidState, "physical slot missing for lease"));
    }

    LeaseEntry* freeLease = nullptr;
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (!m_leases[i].occupied) {
            freeLease = &m_leases[i];
            break;
        }
    }
    if (freeLease == nullptr) {
        return Result<FrameLease>::Failure(MakeError(ErrorCode::OutOfCapacity, "maximum active frame leases reached"));
    }

    FrameLease lease{};
    lease.identity = version;
    lease.leaseId = m_nextLeaseId++;
    lease.frameAttempt = frameAttempt;
    lease.access = access;
    lease.committed = false;
    lease.active = true;

    freeLease->occupied = true;
    freeLease->lease = lease;
    freeLease->physicalSlotIdx = phys->slotIndex;
    ++phys->activeLeaseCount;
    return Result<FrameLease>::Success(lease);
}

Result<void> RenderTexturePool::ValidateLease(uint64_t worldKey, const FrameLease& lease) const noexcept {
    if (!lease.active || lease.leaseId == 0u) {
        return Result<void>::Failure(MakeError(ErrorCode::StaleLease, "lease is inactive or invalid"));
    }
    if (lease.identity.handle.worldKey != worldKey) {
        return Result<void>::Failure(MakeError(ErrorCode::CrossContext, "lease belongs to another world"));
    }
    if (lease.identity.deviceEpoch != m_deviceEpoch) {
        return Result<void>::Failure(MakeError(ErrorCode::DeviceLost, "lease belongs to a lost device epoch"));
    }
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (m_leases[i].occupied && m_leases[i].lease.leaseId == lease.leaseId) {
            if (m_leases[i].lease.identity.bindingSeq != lease.identity.bindingSeq ||
                m_leases[i].lease.identity.contentVersion != lease.identity.contentVersion) {
                return Result<void>::Failure(MakeError(ErrorCode::StaleLease, "lease binding or version stale"));
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::StaleLease, "lease already released or expired"));
}

Result<void> RenderTexturePool::CommitLease(uint64_t leaseId, SubmissionFenceToken useToken) noexcept {
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (m_leases[i].occupied && m_leases[i].lease.leaseId == leaseId) {
            m_leases[i].lease.committed = true;
            m_leases[i].lease.lastUseToken = useToken;
            if (m_leases[i].physicalSlotIdx < m_config.maxPhysicalSlots) {
                RecordRetireToken(m_physicalSlots[m_leases[i].physicalSlotIdx], useToken);
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::StaleLease, "leaseId not found"));
}

Result<void> RenderTexturePool::ReleaseLease(uint64_t leaseId, SubmissionFenceToken optionalUseToken) noexcept {
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (m_leases[i].occupied && m_leases[i].lease.leaseId == leaseId) {
            const uint32_t physIdx = m_leases[i].physicalSlotIdx;
            m_leases[i] = LeaseEntry{};
            if (physIdx < m_config.maxPhysicalSlots) {
                PhysicalSlot& phys = m_physicalSlots[physIdx];
                if (phys.activeLeaseCount > 0u) {
                    --phys.activeLeaseCount;
                }
                if (optionalUseToken.IsValid()) {
                    RecordRetireToken(phys, optionalUseToken);
                }
                TryTransitionRetiringSlot(phys, nullptr);
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::StaleLease, "leaseId not found"));
}

void RenderTexturePool::AbortUncommittedFrame(uint64_t frameAttempt) noexcept {
    // Release uncommitted leases for this frame attempt.
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (m_leases[i].occupied && !m_leases[i].lease.committed && m_leases[i].lease.frameAttempt == frameAttempt) {
            (void)ReleaseLease(m_leases[i].lease.leaseId);
        }
    }
    // Cancel unsubmitted readbacks for this frame attempt.
    for (size_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        if (m_readbacks[i].occupied && m_readbacks[i].frameAttempt == frameAttempt &&
            (m_readbacks[i].state == ReadbackTicketState::Reserved ||
             m_readbacks[i].state == ReadbackTicketState::Recorded)) {
            (void)CancelReadback(m_readbacks[i].requestSeq);
        }
    }
    // Roll back uncommitted candidates for this frame attempt.
    for (uint32_t i = 0; i < m_config.maxLogicalTargets; ++i) {
        LogicalSlot& logical = m_logicalSlots[i];
        if (logical.occupied && logical.hasCandidate && logical.candidateFrameAttempt == frameAttempt) {
            PhysicalSlot* candPhys = FindPhysicalById(logical.candidate.physicalAllocId);
            if (candPhys != nullptr && candPhys->state == PhysicalSlotState::ActiveCandidate) {
                candPhys->state = PhysicalSlotState::Retiring;
                TryTransitionRetiringSlot(*candPhys, nullptr);
            }
            logical.hasCandidate = false;
            logical.candidate = TargetVersionIdentity{};
        }
    }
}

// ---- Async Readback Tickets & Cancellation ----------------------------------

void RenderTexturePool::ReleaseReadbackReservations(ReadbackTicket& ticket, bool releasePhysicalLease) noexcept {
    if (ticket.stagingReserved) {
        if (m_stagingBytesInUse >= ticket.footprint.totalStagingBytes) {
            m_stagingBytesInUse -= ticket.footprint.totalStagingBytes;
        } else {
            m_stagingBytesInUse = 0u;
        }
        ticket.stagingReserved = false;
    }
    if (ticket.deliveryReserved) {
        if (m_pendingDeliveryBytes >= ticket.footprint.totalPayloadBytes) {
            m_pendingDeliveryBytes -= ticket.footprint.totalPayloadBytes;
        } else {
            m_pendingDeliveryBytes = 0u;
        }
        ticket.deliveryReserved = false;
    }
    if (releasePhysicalLease && ticket.leaseId != 0u) {
        const uint64_t lid = ticket.leaseId;
        ticket.leaseId = 0u;
        (void)ReleaseLease(lid, ticket.copyFenceToken);
    }
}

void RenderTexturePool::CancelReadbacksMatching(uint64_t worldKey, LogicalTargetHandle handle,
                                                uint64_t oldBindingSeqOnly, bool matchAllWorld,
                                                uint64_t callerIdFilter) noexcept {
    for (size_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (!t.occupied) continue;
        if (t.state == ReadbackTicketState::Delivered || t.state == ReadbackTicketState::Canceled ||
            t.state == ReadbackTicketState::Failed) {
            continue;
        }
        if (t.worldKey != worldKey) continue;
        if (!matchAllWorld && handle.IsValid() && t.targetHandle != handle) continue;
        if (oldBindingSeqOnly != 0u && t.bindingSeq != oldBindingSeqOnly) continue;
        if (callerIdFilter != 0u && t.callerId != callerIdFilter) continue;
        (void)CancelReadback(t.requestSeq);
    }
}

Result<uint64_t> RenderTexturePool::RequestReadback(uint64_t worldKey, LogicalTargetHandle handle, uint64_t sessionId,
                                                    uint64_t callerId, PixelSubRect region, uint64_t frameAttempt,
                                                    uint64_t tickIndex, bool bindCandidate) noexcept {
    if (!m_initialized) {
        return Result<uint64_t>::Failure(MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized"));
    }
    if (!m_caps.supportsAsyncReadback) {
        RecordFirstError(ErrorCode::UnsupportedPlatform, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::UnsupportedPlatform, "device does not support async readback"));
    }

    const Result<LogicalSlot*> slotRes = ResolveLogicalMutable(worldKey, handle);
    if (slotRes.IsErr()) {
        RecordFirstError(slotRes.Code(), frameAttempt);
        return Result<uint64_t>::Failure(slotRes.GetError());
    }
    const LogicalSlot& logical = *slotRes.Value();
    const RenderTextureDesc& desc = bindCandidate ? logical.candidateDesc : logical.publishedDesc;
    const TargetVersionIdentity& version = bindCandidate ? logical.candidate : logical.published;

    if ((bindCandidate && !logical.hasCandidate) || !version.valid || version.deviceEpoch != m_deviceEpoch) {
        RecordFirstError(ErrorCode::InvalidState, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::InvalidState, "target has no readable content version for readback"));
    }
    if (desc.sampleCount != 1u) {
        RecordFirstError(ErrorCode::UnsupportedPlatform, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::UnsupportedPlatform, "readback only supports single-sample color targets"));
    }
    if (!HasUsage(desc.usage, TargetUsageFlags::CopySrc)) {
        RecordFirstError(ErrorCode::InvalidState, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::InvalidState, "target was created without TargetUsageFlags::CopySrc"));
    }

    const uint32_t bpp = BytesPerPixelForFormat(desc.colorFormat);
    const Result<ReadbackFootprint> fpRes = ComputeReadbackFootprintChecked(
        desc.width, desc.height, region, bpp, m_caps.readbackRowAlignmentBytes, 0u,
        m_caps.readbackOffsetAlignmentBytes);
    if (fpRes.IsErr()) {
        RecordFirstError(fpRes.Code(), frameAttempt);
        return Result<uint64_t>::Failure(fpRes.GetError());
    }
    const ReadbackFootprint& fp = fpRes.Value();

    // Enforce ticket count, staging byte, and pending delivery byte caps BEFORE reserving anything.
    ReadbackTicket* freeTicket = nullptr;
    uint32_t activeTickets = 0u;
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        if (m_readbacks[i].occupied && m_readbacks[i].state != ReadbackTicketState::Delivered &&
            m_readbacks[i].state != ReadbackTicketState::Failed &&
            !(m_readbacks[i].state == ReadbackTicketState::Canceled && !m_readbacks[i].stagingReserved &&
              m_readbacks[i].leaseId == 0u)) {
            ++activeTickets;
        } else if (freeTicket == nullptr) {
            freeTicket = &m_readbacks[i];
        }
    }
    if (freeTicket == nullptr || activeTickets >= m_config.maxInFlightReadbacks) {
        RecordFirstError(ErrorCode::OutOfCapacity, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "max in-flight async readback tickets exceeded"));
    }
    if (fp.totalStagingBytes > (m_config.maxReadbackStagingBytes - m_stagingBytesInUse)) {
        RecordFirstError(ErrorCode::OutOfCapacity, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "async readback staging byte budget exceeded"));
    }
    if (fp.totalPayloadBytes > (m_config.maxPendingDeliveryBytes - m_pendingDeliveryBytes)) {
        RecordFirstError(ErrorCode::OutOfCapacity, frameAttempt);
        return Result<uint64_t>::Failure(
            MakeError(ErrorCode::OutOfCapacity, "async readback pending delivery byte budget exceeded"));
    }

    // Lock the exact source physical allocation & contentVersion with a readback lease.
    const Result<FrameLease> leaseRes =
        AcquireLease(worldKey, handle, frameAttempt, LeaseAccessKind::ReadCopySrc, bindCandidate);
    if (leaseRes.IsErr()) {
        RecordFirstError(leaseRes.Code(), frameAttempt);
        return Result<uint64_t>::Failure(leaseRes.GetError());
    }

    const uint64_t seq = m_nextRequestSeq++;
    *freeTicket = ReadbackTicket{};
    freeTicket->occupied = true;
    freeTicket->state = ReadbackTicketState::Reserved;
    freeTicket->requestSeq = seq;
    freeTicket->sessionId = sessionId;
    freeTicket->worldKey = worldKey;
    freeTicket->callerId = callerId;
    freeTicket->targetHandle = handle;
    freeTicket->bindingSeq = version.bindingSeq;
    freeTicket->contentVersion = version.contentVersion;
    freeTicket->deviceEpoch = m_deviceEpoch;
    freeTicket->frameAttempt = frameAttempt;
    freeTicket->tickIndex = tickIndex;
    freeTicket->region = region;
    freeTicket->format = desc.colorFormat;
    freeTicket->encoding = desc.colorEncoding;
    freeTicket->alphaMode = desc.alphaMode;
    freeTicket->footprint = fp;
    freeTicket->leaseId = leaseRes.Value().leaseId;
    freeTicket->stagingReserved = true;
    freeTicket->deliveryReserved = true;

    m_stagingBytesInUse += fp.totalStagingBytes;
    if (m_stagingBytesInUse > m_peakStagingBytes) {
        m_peakStagingBytes = m_stagingBytesInUse;
    }
    m_pendingDeliveryBytes += fp.totalPayloadBytes;
    const uint32_t newActive = activeTickets + 1u;
    if (newActive > m_peakInFlightReadbacks) {
        m_peakInFlightReadbacks = newActive;
    }

    return Result<uint64_t>::Success(seq);
}

Result<void> RenderTexturePool::MarkReadbackRecorded(uint64_t requestSeq) noexcept {
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (t.occupied && t.requestSeq == requestSeq) {
            if (t.state != ReadbackTicketState::Reserved) {
                return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidState, "readback ticket must be Reserved before Recorded"));
            }
            t.state = ReadbackTicketState::Recorded;
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::NotFound, "readback requestSeq not found"));
}

Result<void> RenderTexturePool::MarkReadbackSubmitted(uint64_t requestSeq, SubmissionFenceToken copyFenceToken,
                                                      Span<const uint8_t> stagingSourceBytes) noexcept {
    if (!copyFenceToken.IsValid() || copyFenceToken.deviceEpoch != m_deviceEpoch) {
        return Result<void>::Failure(
            MakeError(ErrorCode::DeviceLost, "copyFenceToken invalid or from mismatched deviceEpoch"));
    }
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (t.occupied && t.requestSeq == requestSeq) {
            if (t.state != ReadbackTicketState::Reserved && t.state != ReadbackTicketState::Recorded) {
                return Result<void>::Failure(
                    MakeError(ErrorCode::InvalidState, "readback ticket cannot transition to Submitted"));
            }
            if (stagingSourceBytes.Size() > 0u &&
                static_cast<uint64_t>(stagingSourceBytes.Size()) < t.footprint.validEndOffsetBytes) {
                return Result<void>::Failure(
                    MakeError(ErrorCode::BufferTooSmall, "stagingSourceBytes smaller than required validEndOffsetBytes"));
            }
            t.state = ReadbackTicketState::Submitted;
            t.copyFenceToken = copyFenceToken;
            t.stagingSourceData = stagingSourceBytes.Data();
            t.stagingSourceSize = stagingSourceBytes.Size();
            (void)CommitLease(t.leaseId, copyFenceToken);
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::NotFound, "readback requestSeq not found"));
}

Result<void> RenderTexturePool::CancelReadback(uint64_t requestSeq) noexcept {
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (t.occupied && t.requestSeq == requestSeq) {
            if (t.state == ReadbackTicketState::Delivered || t.state == ReadbackTicketState::Canceled) {
                return Result<void>::Success();
            }
            const bool unsubmitted =
                (t.state == ReadbackTicketState::Reserved || t.state == ReadbackTicketState::Recorded);
            t.state = ReadbackTicketState::Canceled;
            ++m_canceledReadbackCount;

            if (unsubmitted) {
                // Unsubmitted cancel: immediately release staging, delivery, and physical lease!
                ReleaseReadbackReservations(t, true);
            } else {
                // Submitted/Ready cancel: immediately release delivery slot, stop logical delivery,
                // but KEEP staging + physical lease alive until GPU copyFenceToken completes!
                if (t.deliveryReserved) {
                    if (m_pendingDeliveryBytes >= t.footprint.totalPayloadBytes) {
                        m_pendingDeliveryBytes -= t.footprint.totalPayloadBytes;
                    } else {
                        m_pendingDeliveryBytes = 0u;
                    }
                    t.deliveryReserved = false;
                }
            }
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeError(ErrorCode::NotFound, "readback requestSeq not found"));
}

void RenderTexturePool::CancelReadbacksForCaller(uint64_t worldKey, uint64_t callerId) noexcept {
    if (!m_initialized || worldKey == 0u || callerId == 0u) {
        return;
    }
    CancelReadbacksMatching(worldKey, LogicalTargetHandle{}, 0u, true, callerId);
}

void RenderTexturePool::PollCompletions(const FenceCompletionState& fences) noexcept {
    if (!m_initialized) {
        return;
    }
    // 1. Poll readback tickets independently (out-of-order completion never blocks ready later tickets).
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (!t.occupied) continue;

        if (t.state == ReadbackTicketState::Submitted) {
            if (t.deviceEpoch == m_deviceEpoch && fences.IsComplete(t.copyFenceToken)) {
                t.state = ReadbackTicketState::Ready;
            }
        } else if (t.state == ReadbackTicketState::Canceled) {
            // Reclaim submitted-then-canceled ticket's staging & physical lease once copyFenceToken completes
            // (or immediately if from a lost old device epoch).
            const bool done = (t.deviceEpoch != m_deviceEpoch) || !t.copyFenceToken.IsValid() ||
                              fences.IsComplete(t.copyFenceToken);
            if (done && (t.stagingReserved || t.leaseId != 0u)) {
                ReleaseReadbackReservations(t, true);
            }
        }
    }

    // 2. Poll retiring physical slots for fence-gated transition to IdleReusable.
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        TryTransitionRetiringSlot(m_physicalSlots[i], &fences);
    }
}

Result<ReadbackDeliveryMeta> RenderTexturePool::TryDeliverReadback(uint64_t requestSeq, uint64_t expectedSessionId,
                                                                   uint64_t expectedWorldKey,
                                                                   uint64_t expectedCallerId,
                                                                   uint64_t expectedBindingSeq,
                                                                   Span<uint8_t> outTightPixels) noexcept {
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (!t.occupied || t.requestSeq != requestSeq) {
            continue;
        }
        if (t.state == ReadbackTicketState::Canceled) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::Canceled, "readback ticket was canceled; delivery rejected"));
        }
        if (t.state == ReadbackTicketState::Delivered) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::InvalidState, "readback ticket already delivered (at-most-once)"));
        }
        if (t.state != ReadbackTicketState::Ready) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::InvalidState, "readback ticket not yet complete/ready"));
        }
        if (t.deviceEpoch != m_deviceEpoch) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::DeviceLost, "readback ticket belongs to a lost device epoch"));
        }
        if (t.worldKey != expectedWorldKey) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::CrossContext, "readback delivery worldKey mismatch"));
        }
        if (t.sessionId != expectedSessionId || t.callerId != expectedCallerId) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::StaleLease, "readback delivery sessionId or callerId mismatch"));
        }
        if (expectedBindingSeq != 0u && t.bindingSeq != expectedBindingSeq) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::StaleLease, "readback delivery bindingSeq mismatch"));
        }
        // Re-verify target handle is still alive in the same world and generation!
        const Result<const LogicalSlot*> liveTarget = ResolveLogicalConst(expectedWorldKey, t.targetHandle);
        if (liveTarget.IsErr()) {
            t.state = ReadbackTicketState::Canceled;
            ++m_canceledReadbackCount;
            ReleaseReadbackReservations(t, true);
            return Result<ReadbackDeliveryMeta>::Failure(liveTarget.GetError());
        }
        if (static_cast<uint64_t>(outTightPixels.Size()) < t.footprint.totalPayloadBytes) {
            return Result<ReadbackDeliveryMeta>::Failure(
                MakeError(ErrorCode::BufferTooSmall, "output buffer smaller than tight readback payload"));
        }

        // Strip row alignment padding row-by-row (top row first, zero padding sentinel leakage!).
        if (t.stagingSourceData != nullptr && t.stagingSourceSize >= t.footprint.validEndOffsetBytes) {
            const uint64_t b = t.footprint.rowPayloadBytes;
            const uint64_t p = t.footprint.physicalRowPitchBytes;
            const uint64_t o = t.footprint.alignedOffsetBytes;
            for (uint32_t row = 0; row < t.footprint.regionHeight; ++row) {
                const uint8_t* srcRow = t.stagingSourceData + o + static_cast<uint64_t>(row) * p;
                uint8_t* dstRow = outTightPixels.Data() + static_cast<uint64_t>(row) * b;
                std::memcpy(dstRow, srcRow, static_cast<size_t>(b));
            }
        }

        ReadbackDeliveryMeta meta{};
        meta.requestSeq = t.requestSeq;
        meta.sessionId = t.sessionId;
        meta.worldKey = t.worldKey;
        meta.callerId = t.callerId;
        meta.targetHandle = t.targetHandle;
        meta.bindingSeq = t.bindingSeq;
        meta.contentVersion = t.contentVersion;
        meta.deviceEpoch = t.deviceEpoch;
        meta.frameAttempt = t.frameAttempt;
        meta.tickIndex = t.tickIndex;
        meta.region = t.region;
        meta.format = t.format;
        meta.encoding = t.encoding;
        meta.alphaMode = t.alphaMode;
        meta.sourceRowPitchBytes = t.footprint.physicalRowPitchBytes;
        meta.outputRowPitchBytes = t.footprint.rowPayloadBytes;
        meta.outputByteSize = t.footprint.totalPayloadBytes;

        t.state = ReadbackTicketState::Delivered;
        ++m_deliveredReadbackCount;
        ReleaseReadbackReservations(t, true);
        return Result<ReadbackDeliveryMeta>::Success(meta);
    }
    return Result<ReadbackDeliveryMeta>::Failure(MakeError(ErrorCode::NotFound, "readback requestSeq not found"));
}

ReadbackTicketState RenderTexturePool::GetReadbackState(uint64_t requestSeq) const noexcept {
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        if (m_readbacks[i].occupied && m_readbacks[i].requestSeq == requestSeq) {
            return m_readbacks[i].state;
        }
    }
    return ReadbackTicketState::Empty;
}

Result<ReadbackFootprint> RenderTexturePool::GetReadbackFootprint(uint64_t requestSeq) const noexcept {
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        if (m_readbacks[i].occupied && m_readbacks[i].requestSeq == requestSeq) {
            return Result<ReadbackFootprint>::Success(m_readbacks[i].footprint);
        }
    }
    return Result<ReadbackFootprint>::Failure(MakeError(ErrorCode::NotFound, "readback requestSeq not found"));
}

// ---- Device Lost Recovery ---------------------------------------------------

Result<void> RenderTexturePool::OnDeviceLost(uint32_t newDeviceEpoch, FenceCompletionState* optionalFences) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(MakeError(ErrorCode::InvalidState, "RenderTexturePool not initialized"));
    }
    if (newDeviceEpoch <= m_deviceEpoch) {
        return Result<void>::Failure(
            MakeError(ErrorCode::VersionMismatch, "newDeviceEpoch must strictly exceed current deviceEpoch"));
    }

    // 1. Advance epoch first so old-epoch completions and pool reuse are permanently isolated.
    m_deviceEpoch = newDeviceEpoch;
    if (optionalFences != nullptr) {
        optionalFences->ResetForNewEpoch(newDeviceEpoch);
    }

    // 2. Immediately cancel ALL readback tickets from lost epochs and release their reservations.
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        ReadbackTicket& t = m_readbacks[i];
        if (!t.occupied) continue;
        if (t.state != ReadbackTicketState::Delivered && t.state != ReadbackTicketState::Canceled) {
            t.state = ReadbackTicketState::Canceled;
            ++m_canceledReadbackCount;
        }
        ReleaseReadbackReservations(t, true);
    }

    // 3. Release all remaining old-epoch frame leases.
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (m_leases[i].occupied) {
            m_leases[i] = LeaseEntry{};
        }
    }

    // 4. Discard ALL old-epoch physical pool entries (they must NEVER enter the new-epoch pool!).
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        m_physicalSlots[i] = PhysicalSlot{};
        m_physicalSlots[i].slotIndex = i;
    }
    m_residentBytes = 0u;

    // 5. Preserve CPU RenderTextureDesc and logical handles, but mark all content invalid
    //    until rebuilt and fully cleared/redrawn on the new deviceEpoch!
    for (uint32_t i = 0; i < m_config.maxLogicalTargets; ++i) {
        LogicalSlot& logical = m_logicalSlots[i];
        if (!logical.occupied) continue;
        logical.published.valid = false;
        logical.published.physicalAllocId = PhysicalAllocationId{};
        logical.historyFront.valid = false;
        logical.historyFront.physicalAllocId = PhysicalAllocationId{};
        logical.hasCandidate = false;
        logical.candidate = TargetVersionIdentity{};
        logical.bindingSeq = m_nextBindingSeq++;
    }

    return Result<void>::Success();
}

// ---- Accounting & Inspection ------------------------------------------------

RenderTexturePoolStats RenderTexturePool::Stats() const noexcept {
    RenderTexturePoolStats s{};
    s.currentDeviceEpoch = m_deviceEpoch;
    s.residentBytes = m_residentBytes;
    s.peakResidentBytes = m_peakResidentBytes;
    s.stagingBytesInUse = m_stagingBytesInUse;
    s.peakStagingBytes = m_peakStagingBytes;
    s.pendingDeliveryBytes = m_pendingDeliveryBytes;
    s.peakInFlightReadbacks = m_peakInFlightReadbacks;
    s.poolHitCount = m_poolHitCount;
    s.poolMissCount = m_poolMissCount;
    s.rejectedAcquireCount = m_rejectedAcquireCount;
    s.canceledReadbackCount = m_canceledReadbackCount;
    s.deliveredReadbackCount = m_deliveredReadbackCount;
    s.firstError = m_firstError;
    s.firstErrorFrameAttempt = m_firstErrorFrameAttempt;

    for (uint32_t i = 0; i < m_config.maxLogicalTargets; ++i) {
        if (m_logicalSlots[i].occupied) {
            ++s.activeLogicalCount;
        }
    }
    for (uint32_t i = 0; i < m_config.maxPhysicalSlots; ++i) {
        const PhysicalSlot& p = m_physicalSlots[i];
        if (!p.allocated) continue;
        switch (p.state) {
            case PhysicalSlotState::ActivePublished: ++s.activePublishedPhysicalCount; break;
            case PhysicalSlotState::ActiveCandidate: ++s.activeCandidatePhysicalCount; break;
            case PhysicalSlotState::Retiring: ++s.retiringPhysicalCount; break;
            case PhysicalSlotState::IdleReusable: ++s.idleReusablePhysicalCount; break;
            case PhysicalSlotState::Free: break;
        }
    }
    for (size_t i = 0; i < kMaxActiveLeases; ++i) {
        if (m_leases[i].occupied) {
            ++s.activeLeaseCount;
        }
    }
    for (uint32_t i = 0; i < m_config.maxInFlightReadbacks; ++i) {
        const ReadbackTicket& t = m_readbacks[i];
        if (!t.occupied) continue;
        if (t.state == ReadbackTicketState::Reserved || t.state == ReadbackTicketState::Recorded ||
            t.state == ReadbackTicketState::Submitted || t.state == ReadbackTicketState::Ready ||
            (t.state == ReadbackTicketState::Canceled && (t.stagingReserved || t.leaseId != 0u))) {
            ++s.inFlightReadbackCount;
        }
    }
    return s;
}

bool RenderTexturePool::IsPhysicalSlotReusable(PhysicalAllocationId allocId) const noexcept {
    const PhysicalSlot* p = FindPhysicalById(allocId);
    return p != nullptr && p->state == PhysicalSlotState::IdleReusable && p->activeLeaseCount == 0u &&
           p->deviceEpoch == m_deviceEpoch;
}

Result<void> RenderTexturePool::RecordPublishedUse(uint64_t worldKey, LogicalTargetHandle handle,
                                                    SubmissionFenceToken useToken) noexcept {
    const Result<TargetVersionIdentity> version = QueryPublishedVersion(worldKey, handle);
    if (version.IsErr()) {
        return version.GetError();
    }
    PhysicalSlot* slot = FindPhysicalById(version.Value().physicalAllocId);
    if (slot == nullptr || slot->state != PhysicalSlotState::ActivePublished ||
        useToken.deviceEpoch != m_deviceEpoch || useToken.value == 0u) {
        return Result<void>::Failure(MakeError(ErrorCode::StaleLease, "published target or reader fence expired"));
    }
    if (!CanRecordQueue(*slot, useToken.queueId)) {
        return Result<void>::Failure(MakeError(ErrorCode::OutOfCapacity, "target reader queue limit"));
    }
    RecordRetireToken(*slot, useToken);
    return Result<void>::Success();
}

PhysicalSlotState RenderTexturePool::GetPhysicalSlotState(PhysicalAllocationId allocId) const noexcept {
    const PhysicalSlot* p = FindPhysicalById(allocId);
    return p != nullptr ? p->state : PhysicalSlotState::Free;
}

} // namespace nova::presentation::targets
