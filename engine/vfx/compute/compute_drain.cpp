#include "compute_drain.hpp"

namespace nova::vfx::compute {
namespace {

[[nodiscard]] Error MakeDrainError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("VFX.Compute.Drain"), StringView(message), position};
}

} // namespace

// ============================================================================
// GroupDrainLatch
// ============================================================================

void GroupDrainLatch::EvaluateSubstep(const DrainCheckInputs& inputs) noexcept {
    // Once latched, preserve the exact first drain step across subsequent substeps (particle-runtime.md §4).
    if (latched) {
        return;
    }
    // Visibility (allOffscreen / zeroAlpha / zeroVisibleSegments) MUST NOT satisfy drain!
    if (inputs.hasFutureScheduledEmission || inputs.hasPendingDelayedControl || inputs.loopingActive) {
        return;
    }
    if (inputs.aliveParticles != 0u || inputs.pendingCascadeEvents != 0u || inputs.liveTrailPoints != 0u) {
        return;
    }
    latched = true;
    firstDrainStep = inputs.substepIndex;
}

// ============================================================================
// AsyncSummaryRing
// ============================================================================

Result<void> AsyncSummaryRing::Initialize(uint32_t capacity) noexcept {
    if (capacity == 0u || capacity > kMaxAsyncSummaryRingCapacity) {
        return Result<void>::Failure(
            MakeDrainError(ErrorCode::InvalidArgument, "AsyncSummaryRing capacity out of range 1..32", 1u));
    }
    Reset();
    m_capacity = capacity;
    return Result<void>::Success();
}

void AsyncSummaryRing::Reset() noexcept {
    for (uint32_t i = 0u; i < kMaxAsyncSummaryRingCapacity; ++i) {
        m_slots[i] = AsyncSummaryTicket{};
    }
    m_capacity = 0u;
    m_occupied = 0u;
    m_writeCursor = 0u;
    m_readCursor = 0u;
}

bool AsyncSummaryRing::TryEnqueue(uint64_t deviceGeneration, uint64_t worldKey, uint64_t instanceId,
                                  const ComputeCompletionSummary& summary,
                                  rhi::SubmissionToken completionToken) noexcept {
    if (m_capacity == 0u || m_occupied >= m_capacity) {
        return false;
    }
    AsyncSummaryTicket& slot = m_slots[m_writeCursor];
    if (slot.state != AsyncSummarySlotState::Free) {
        return false;
    }
    slot.slotIndex = m_writeCursor;
    slot.deviceGeneration = deviceGeneration;
    slot.worldKey = worldKey;
    slot.instanceId = instanceId;
    slot.playGeneration = summary.playGeneration;
    slot.submitId = summary.submitId;
    slot.completionToken = completionToken;
    slot.payload = summary;
    slot.state = AsyncSummarySlotState::InFlightGpu;

    m_writeCursor = (m_writeCursor + 1u) % m_capacity;
    ++m_occupied;
    return true;
}

void AsyncSummaryRing::MarkFenceCompleted(uint32_t deviceEpoch, uint64_t completedFenceValue) noexcept {
    if (m_capacity == 0u || m_occupied == 0u) {
        return;
    }
    for (uint32_t i = 0u; i < m_capacity; ++i) {
        AsyncSummaryTicket& slot = m_slots[i];
        if (slot.state == AsyncSummarySlotState::InFlightGpu && slot.completionToken.epoch == deviceEpoch &&
            slot.completionToken.value <= completedFenceValue) {
            slot.state = AsyncSummarySlotState::HostReadable;
        }
    }
}

bool AsyncSummaryRing::TryPopReadable(AsyncSummaryTicket& outTicket) noexcept {
    if (m_capacity == 0u || m_occupied == 0u) {
        return false;
    }
    AsyncSummaryTicket& slot = m_slots[m_readCursor];
    if (slot.state != AsyncSummarySlotState::HostReadable) {
        return false;
    }
    outTicket = slot;
    slot = AsyncSummaryTicket{};
    m_readCursor = (m_readCursor + 1u) % m_capacity;
    --m_occupied;
    return true;
}

uint64_t AsyncSummaryRing::InvalidateDeviceGeneration(uint64_t lostDeviceGeneration) noexcept {
    if (m_capacity == 0u || m_occupied == 0u) {
        return 0u;
    }
    FixedArray<AsyncSummaryTicket, kMaxAsyncSummaryRingCapacity> survivors{};
    uint32_t survivingCount = 0u;
    uint64_t invalidated = 0u;

    for (uint32_t offset = 0u; offset < m_occupied; ++offset) {
        const uint32_t idx = (m_readCursor + offset) % m_capacity;
        const AsyncSummaryTicket& ticket = m_slots[idx];
        if (ticket.state == AsyncSummarySlotState::Free) {
            continue;
        }
        if (ticket.deviceGeneration == lostDeviceGeneration) {
            ++invalidated;
        } else {
            survivors[survivingCount] = ticket;
            survivors[survivingCount].slotIndex = survivingCount;
            ++survivingCount;
        }
    }

    if (invalidated > 0u) {
        for (uint32_t i = 0u; i < m_capacity; ++i) {
            if (i < survivingCount) {
                m_slots[i] = survivors[i];
            } else {
                m_slots[i] = AsyncSummaryTicket{};
            }
        }
        m_occupied = survivingCount;
        m_readCursor = 0u;
        m_writeCursor = survivingCount % m_capacity;
    }
    return invalidated;
}

uint32_t AsyncSummaryRing::CountPendingForInstance(uint64_t worldKey, uint64_t instanceId,
                                                   uint32_t playGeneration) const noexcept {
    if (m_capacity == 0u || m_occupied == 0u) {
        return 0u;
    }
    uint32_t count = 0u;
    for (uint32_t offset = 0u; offset < m_occupied; ++offset) {
        const uint32_t idx = (m_readCursor + offset) % m_capacity;
        const AsyncSummaryTicket& ticket = m_slots[idx];
        if (ticket.state == AsyncSummarySlotState::Free) {
            continue;
        }
        if (ticket.worldKey == worldKey && ticket.instanceId == instanceId &&
            (playGeneration == 0u || ticket.playGeneration == playGeneration)) {
            ++count;
        }
    }
    return count;
}

uint64_t AsyncSummaryRing::HighestPendingFenceValue(uint32_t deviceEpoch) const noexcept {
    if (m_capacity == 0u || m_occupied == 0u) {
        return 0u;
    }
    uint64_t highest = 0u;
    for (uint32_t offset = 0u; offset < m_occupied; ++offset) {
        const uint32_t idx = (m_readCursor + offset) % m_capacity;
        const AsyncSummaryTicket& ticket = m_slots[idx];
        if (ticket.state == AsyncSummarySlotState::Free) {
            continue;
        }
        if (ticket.completionToken.epoch == deviceEpoch && ticket.completionToken.value > highest) {
            highest = ticket.completionToken.value;
        }
    }
    return highest;
}

uint64_t AsyncSummaryRing::ReclaimCompletedStaleTickets(uint64_t worldKey, uint64_t instanceId,
                                                        uint32_t activePlayGeneration, uint32_t deviceEpoch,
                                                        uint64_t completedFenceValue) noexcept {
    if (m_capacity == 0u || m_occupied == 0u) {
        return 0u;
    }
    FixedArray<AsyncSummaryTicket, kMaxAsyncSummaryRingCapacity> survivors{};
    uint32_t survivingCount = 0u;
    uint64_t reclaimed = 0u;

    for (uint32_t offset = 0u; offset < m_occupied; ++offset) {
        const uint32_t idx = (m_readCursor + offset) % m_capacity;
        const AsyncSummaryTicket& ticket = m_slots[idx];
        if (ticket.state == AsyncSummarySlotState::Free) {
            continue;
        }
        const bool isStalePlayGen = (ticket.worldKey == worldKey && ticket.instanceId == instanceId &&
                                     ticket.playGeneration != activePlayGeneration);
        const bool fenceDone =
            (ticket.completionToken.epoch == deviceEpoch && ticket.completionToken.value <= completedFenceValue);
        if (isStalePlayGen && fenceDone) {
            ++reclaimed;
        } else {
            survivors[survivingCount] = ticket;
            survivors[survivingCount].slotIndex = survivingCount;
            ++survivingCount;
        }
    }

    if (reclaimed > 0u) {
        for (uint32_t i = 0u; i < m_capacity; ++i) {
            if (i < survivingCount) {
                m_slots[i] = survivors[i];
            } else {
                m_slots[i] = AsyncSummaryTicket{};
            }
        }
        m_occupied = survivingCount;
        m_readCursor = 0u;
        m_writeCursor = survivingCount % m_capacity;
    }
    return reclaimed;
}

// ============================================================================
// DrainCompletionCoordinator
// ============================================================================

Result<void> DrainCompletionCoordinator::Initialize(uint64_t worldKey, uint64_t instanceId, uint32_t playGeneration,
                                                    uint64_t deviceGeneration, uint32_t groupCount,
                                                    uint32_t summaryRingCapacity) noexcept {
    if (worldKey == 0u || instanceId == 0u || playGeneration == 0u || deviceGeneration == 0u || groupCount == 0u ||
        groupCount > kMaxComputeDependencyGroups) {
        return Result<void>::Failure(
            MakeDrainError(ErrorCode::InvalidArgument, "invalid DrainCompletionCoordinator identity or groupCount", 2u));
    }
    const Result<void> ringRes = m_ring.Initialize(summaryRingCapacity);
    if (ringRes.IsErr()) {
        return ringRes;
    }

    m_counters = DrainCoordinatorCounters{};
    m_initialized = true;
    return ResetForNewPlayGeneration(worldKey, instanceId, playGeneration, deviceGeneration, groupCount);
}

Result<void> DrainCompletionCoordinator::ResetForNewPlayGeneration(uint64_t worldKey, uint64_t instanceId,
                                                                   uint32_t newPlayGeneration,
                                                                   uint64_t deviceGeneration,
                                                                   uint32_t groupCount) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeDrainError(ErrorCode::InvalidState, "DrainCompletionCoordinator not initialized", 3u));
    }
    if (worldKey == 0u || instanceId == 0u || newPlayGeneration == 0u || deviceGeneration == 0u || groupCount == 0u ||
        groupCount > kMaxComputeDependencyGroups) {
        return Result<void>::Failure(
            MakeDrainError(ErrorCode::InvalidArgument, "invalid playGeneration parameters", 4u));
    }

    m_worldKey = worldKey;
    m_instanceId = instanceId;
    m_playGeneration = newPlayGeneration;
    m_deviceGeneration = deviceGeneration;
    m_groupCount = groupCount;
    m_canceled = false;
    m_completionDispatched = false;
    m_suppressHistoryNotifications = false;
    m_hasPendingRetry = false;
    m_postDispatchDrawFailed = false;
    m_deviceLost = false;
    m_failedDrawSubmitId = 0u;
    m_highestSubmittedFence = 0u;
    m_confirmedCompletionStep = 0u;

    for (uint32_t g = 0u; g < kMaxComputeDependencyGroups; ++g) {
        m_groupLatches[g].Reset(g);
        m_groupConfirmed[g] = false;
        m_groupConfirmedStep[g] = 0u;
        m_groupSummaryPendingRetry[g] = false;
    }
    return Result<void>::Success();
}

void DrainCompletionCoordinator::RecordGroupSubstep(uint32_t groupIndex, const DrainCheckInputs& inputs) noexcept {
    if (!m_initialized || groupIndex >= m_groupCount) {
        return;
    }
    const bool wasLatched = m_groupLatches[groupIndex].latched;
    m_groupLatches[groupIndex].EvaluateSubstep(inputs);
    if (!wasLatched && m_groupLatches[groupIndex].latched) {
        m_groupSummaryPendingRetry[groupIndex] = true;
        m_hasPendingRetry = true;
    }
}

void DrainCompletionCoordinator::TrySubmitSummaries(uint64_t advanceSeq, uint64_t submitId,
                                                    rhi::SubmissionToken completionToken,
                                                    bool suppressHistoryNotifications) noexcept {
    if (!m_initialized) {
        return;
    }
    if (suppressHistoryNotifications) {
        m_suppressHistoryNotifications = true;
    }

    bool anyPending = false;
    for (uint32_t g = 0u; g < m_groupCount; ++g) {
        const GroupDrainLatch& latch = m_groupLatches[g];
        if (!latch.latched || m_groupConfirmed[g]) {
            m_groupSummaryPendingRetry[g] = false;
            continue;
        }
        ComputeCompletionSummary summary{};
        summary.groupId = latch.groupId;
        summary.playGeneration = m_playGeneration;
        summary.advanceSeq = advanceSeq;
        summary.submitId = submitId;
        summary.drained = 1u;
        summary.errorBits = latch.errorBits;
        summary.firstDrainStep = latch.firstDrainStep;

        if (m_ring.TryEnqueue(m_deviceGeneration, m_worldKey, m_instanceId, summary, completionToken)) {
            ++m_counters.summariesEnqueued;
            if (completionToken.value > m_highestSubmittedFence) {
                m_highestSubmittedFence = completionToken.value;
            }
            m_groupSummaryPendingRetry[g] = false;
        } else {
            // Ring full: preserve GPU latched step and retry on next available poll/submit without blocking.
            ++m_counters.summariesDelayedRingFull;
            m_groupSummaryPendingRetry[g] = true;
            anyPending = true;
        }
    }
    m_hasPendingRetry = anyPending;
}

bool DrainCompletionCoordinator::PollAndConsume(uint32_t deviceEpoch, uint64_t completedFenceValue,
                                                uint64_t& outCompletedStep) noexcept {
    outCompletedStep = 0u;
    if (!m_initialized) {
        return false;
    }
    m_ring.MarkFenceCompleted(deviceEpoch, completedFenceValue);

    bool dispatchedNow = false;
    AsyncSummaryTicket ticket{};
    while (m_ring.TryPopReadable(ticket)) {
        uint64_t step = 0u;
        if (ConsumeSummaryTicket(ticket, step)) {
            dispatchedNow = true;
            outCompletedStep = step;
        }
    }
    return dispatchedNow;
}

bool DrainCompletionCoordinator::ConsumeSummaryTicket(const AsyncSummaryTicket& ticket,
                                                      uint64_t& outCompletedStep) noexcept {
    outCompletedStep = 0u;
    if (!m_initialized) {
        return false;
    }
    if (ticket.deviceGeneration != m_deviceGeneration) {
        ++m_counters.staleDeviceGenRejected;
        return false;
    }
    if (ticket.worldKey != m_worldKey || ticket.instanceId != m_instanceId ||
        ticket.playGeneration != m_playGeneration || ticket.payload.playGeneration != m_playGeneration) {
        ++m_counters.stalePlayGenRejected;
        return false;
    }
    if (ticket.completionToken.value > m_counters.lastReclaimToken) {
        m_counters.lastReclaimToken = ticket.completionToken.value;
    }
    ++m_counters.summariesConsumed;

    if (m_canceled) {
        ++m_counters.canceledSuppressed;
        return false;
    }
    if (m_completionDispatched) {
        ++m_counters.deduplicatedSummaries;
        return false;
    }

    const uint32_t g = ticket.payload.groupId;
    if (g >= m_groupCount) {
        return false;
    }
    if (ticket.payload.drained == 0u) {
        return false;
    }

    if (m_groupConfirmed[g]) {
        ++m_counters.deduplicatedSummaries;
        return false;
    }
    m_groupConfirmed[g] = true;
    m_groupConfirmedStep[g] = ticket.payload.firstDrainStep;
    m_groupSummaryPendingRetry[g] = false;

    uint64_t maxStep = 0u;
    for (uint32_t i = 0u; i < m_groupCount; ++i) {
        if (!m_groupConfirmed[i]) {
            return false;
        }
        if (m_groupConfirmedStep[i] > maxStep) {
            maxStep = m_groupConfirmedStep[i];
        }
    }

    // All groups confirmed drain: occupy one-shot dispatch flag BEFORE firing callback.
    m_confirmedCompletionStep = maxStep;
    m_completionDispatched = true;

    if (m_suppressHistoryNotifications) {
        ++m_counters.rebuildHistorySuppressed;
        return false;
    }

    ++m_counters.completionNotificationsDispatched;
    outCompletedStep = maxStep;
    return true;
}

void DrainCompletionCoordinator::Cancel() noexcept {
    m_canceled = true;
}

void DrainCompletionCoordinator::OnDeviceLost() noexcept {
    if (!m_initialized) {
        return;
    }
    m_deviceLost = true;
    m_counters.ticketsInvalidatedOnDeviceLost += m_ring.InvalidateDeviceGeneration(m_deviceGeneration);
    // Keep m_completionDispatched intact (device loss MUST NOT reset already-dispatched completion!).
    // Unconfirmed latched groups will retry after rebuild.
    bool anyPending = false;
    for (uint32_t g = 0u; g < m_groupCount; ++g) {
        if (m_groupLatches[g].latched && !m_groupConfirmed[g]) {
            m_groupSummaryPendingRetry[g] = true;
            anyPending = true;
        }
    }
    m_hasPendingRetry = anyPending;
}

void DrainCompletionCoordinator::OnDeviceRebuilt(uint64_t nextDeviceGeneration) noexcept {
    if (!m_initialized || nextDeviceGeneration <= m_deviceGeneration) {
        return;
    }
    m_deviceGeneration = nextDeviceGeneration;
    m_deviceLost = false;
    m_postDispatchDrawFailed = false;
    m_failedDrawSubmitId = 0u;
}

void DrainCompletionCoordinator::MarkPostDispatchDrawFailed(uint64_t submitId) noexcept {
    if (!m_initialized) {
        return;
    }
    m_postDispatchDrawFailed = true;
    m_failedDrawSubmitId = submitId;
    ++m_counters.postDispatchDrawFailuresRecorded;
}

void DrainCompletionCoordinator::ResolvePostDispatchDrawFailure(uint64_t submitId) noexcept {
    if (!m_initialized || !m_postDispatchDrawFailed) {
        return;
    }
    if (submitId == 0u || submitId >= m_failedDrawSubmitId) {
        m_postDispatchDrawFailed = false;
        m_failedDrawSubmitId = 0u;
    }
}

SlotReuseSafetyReport DrainCompletionCoordinator::CheckSlotReuseSafety(uint32_t deviceEpoch,
                                                                       uint64_t completedFenceValue) const noexcept {
    SlotReuseSafetyReport rep{};
    if (!m_initialized) {
        rep.blockReason = SlotReuseBlockReason::NotInitialized;
        return rep;
    }
    rep.inFlightTicketCount = m_ring.CountPendingForInstance(m_worldKey, m_instanceId, m_playGeneration);
    rep.highestPendingFence = m_ring.HighestPendingFenceValue(deviceEpoch);
    if (m_highestSubmittedFence > rep.highestPendingFence) {
        rep.highestPendingFence = m_highestSubmittedFence;
    }
    rep.failedDrawSubmitId = m_failedDrawSubmitId;

    if (m_deviceLost) {
        rep.blockReason = SlotReuseBlockReason::DeviceLostPendingRebuild;
        return rep;
    }
    if (m_postDispatchDrawFailed) {
        rep.blockReason = SlotReuseBlockReason::PostDispatchDrawFailed;
        return rep;
    }
    if (!m_canceled && !m_completionDispatched) {
        if (m_hasPendingRetry) {
            rep.blockReason = SlotReuseBlockReason::PendingSummaryRetry;
            return rep;
        }
        if (rep.inFlightTicketCount > 0u || completedFenceValue < rep.highestPendingFence) {
            rep.blockReason = SlotReuseBlockReason::PendingAsyncSummaryInFlight;
            return rep;
        }
        rep.blockReason = SlotReuseBlockReason::GroupStillRunning;
        return rep;
    }
    // Even if canceled or completed, wait until GPU fence passes any in-flight tickets for this playGeneration.
    if (rep.inFlightTicketCount > 0u && completedFenceValue < rep.highestPendingFence) {
        rep.blockReason = SlotReuseBlockReason::PendingAsyncSummaryInFlight;
        return rep;
    }
    if (completedFenceValue < m_highestSubmittedFence) {
        rep.blockReason = SlotReuseBlockReason::PendingAsyncSummaryInFlight;
        return rep;
    }

    rep.safeToReuse = true;
    rep.blockReason = SlotReuseBlockReason::Safe;
    return rep;
}

Result<void> DrainCompletionCoordinator::TryReuseSlotForNewPlayGeneration(
    uint64_t worldKey, uint64_t instanceId, uint32_t newPlayGeneration, uint64_t deviceGeneration, uint32_t groupCount,
    uint32_t deviceEpoch, uint64_t completedFenceValue) noexcept {
    if (!m_initialized) {
        return Result<void>::Failure(
            MakeDrainError(ErrorCode::InvalidState, "DrainCompletionCoordinator not initialized", 10u));
    }
    if (newPlayGeneration == 0u || newPlayGeneration <= m_playGeneration) {
        return Result<void>::Failure(
            MakeDrainError(ErrorCode::InvalidArgument, "newPlayGeneration must strictly increase", 11u));
    }
    const SlotReuseSafetyReport safety = CheckSlotReuseSafety(deviceEpoch, completedFenceValue);
    if (!safety.safeToReuse) {
        ++m_counters.staleSlotReuseRejected;
        return Result<void>::Failure(MakeDrainError(
            ErrorCode::InvalidState,
            "slot reuse rejected: delayed completion, pending summary, or post-dispatch draw failure still active",
            static_cast<uint32_t>(safety.blockReason)));
    }
    // Reclaim any completed tickets from the previous playGeneration before activating the new generation.
    m_counters.staleTicketsReclaimed += m_ring.ReclaimCompletedStaleTickets(
        m_worldKey, m_instanceId, newPlayGeneration, deviceEpoch, completedFenceValue);
    return ResetForNewPlayGeneration(worldKey, instanceId, newPlayGeneration, deviceGeneration, groupCount);
}

InstanceCompletionStatus DrainCompletionCoordinator::Status() const noexcept {
    if (m_canceled) {
        return InstanceCompletionStatus::Canceled;
    }
    if (m_completionDispatched) {
        return InstanceCompletionStatus::Completed;
    }
    bool allLatched = m_groupCount > 0u;
    for (uint32_t g = 0u; g < m_groupCount; ++g) {
        if (!m_groupLatches[g].latched) {
            allLatched = false;
            break;
        }
    }
    return allLatched ? InstanceCompletionStatus::UnknownPendingReceipt : InstanceCompletionStatus::Running;
}

} // namespace nova::vfx::compute
