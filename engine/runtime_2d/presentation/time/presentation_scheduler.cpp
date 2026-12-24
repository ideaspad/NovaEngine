#include "presentation_scheduler.hpp"

namespace nova::presentation::time {

// ============================================================================
// ControlCommandDoubleBuffer
// ============================================================================

Result<void> ControlCommandDoubleBuffer::Initialize(const ControlQueueConfig& config) noexcept {
    if (config.commandCapacityPerPage == 0u || config.commandCapacityPerPage > kMaxCommandsPerPage) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid control command capacity");
    }
    if (config.payloadCapacityBytesPerPage > kMaxPayloadBytesPerPage) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid control payload capacity");
    }
    m_commandCapacity = config.commandCapacityPerPage;
    m_payloadCapacity = config.payloadCapacityBytesPerPage;
    m_initialized = true;
    ClearAll();
    return Result<void>::Success();
}

void ControlCommandDoubleBuffer::ClearAll() noexcept {
    m_activePage = 0u;
    m_pages[0].count = 0u;
    m_pages[0].payloadBytes = 0u;
    m_pages[1].count = 0u;
    m_pages[1].payloadBytes = 0u;
}

Result<void> ControlCommandDoubleBuffer::EnqueueForNextTurn(const ControlCommand& cmd, Span<const uint8_t> payload,
                                                            QueueOverflowDetail* outOverflow) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "ControlCommandDoubleBuffer not initialized");
    }
    if (cmd.kind == ControlCommandKind::None ||
        static_cast<uint8_t>(cmd.kind) > static_cast<uint8_t>(ControlCommandKind::Release) || !cmd.target.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid control command or target");
    }
    if (cmd.kind == ControlCommandKind::SetRate && cmd.rateFixed > kMaxPlaybackRateFixed) {
        return MakeTimeError(ErrorCode::InvalidArgument, "control command rateFixed out of range");
    }

    Page& next = m_pages[NextPageIndex()];
    if (!CheckQueueCapacity(m_commandCapacity, next.count, 0u, 1u)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::NextTurnControlCommands;
            outOverflow->requiredCount = 1u;
            outOverflow->availableCount = AvailableQueueCapacity(m_commandCapacity, next.count, 0u);
            outOverflow->firstFailingKey = {};
            outOverflow->firstFailingOpIndex = static_cast<uint32_t>(next.count + 1u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "next-turn control command page full");
    }
    const size_t payloadBytes = payload.Size();
    if (payloadBytes > UINT32_MAX || !CheckQueueCapacity(m_payloadCapacity, next.payloadBytes, 0u, payloadBytes)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ControlPayload;
            outOverflow->requiredCount = payloadBytes;
            outOverflow->availableCount = AvailableQueueCapacity(m_payloadCapacity, next.payloadBytes, 0u);
            outOverflow->firstFailingKey = {};
            outOverflow->firstFailingOpIndex = static_cast<uint32_t>(next.count + 1u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "next-turn control payload page full");
    }

    ControlCommand stored = cmd;
    stored.payloadOffset = static_cast<uint32_t>(next.payloadBytes);
    stored.payloadSize = static_cast<uint32_t>(payloadBytes);
    if (payloadBytes > 0u) {
        memcpy(next.payload.Data() + next.payloadBytes, payload.Data(), payloadBytes);
        next.payloadBytes += payloadBytes;
    }
    next.commands[next.count++] = stored;
    return Result<void>::Success();
}

ControlCommandDoubleBuffer::CallbackBookmark ControlCommandDoubleBuffer::CaptureNextTurnBookmark() const noexcept {
    const Page& next = m_pages[NextPageIndex()];
    return CallbackBookmark{next.count, next.payloadBytes};
}

void ControlCommandDoubleBuffer::RollbackNextTurnTo(CallbackBookmark bookmark) noexcept {
    Page& next = m_pages[NextPageIndex()];
    if (bookmark.commandCount <= next.count) {
        next.count = bookmark.commandCount;
    }
    if (bookmark.payloadBytes <= next.payloadBytes) {
        next.payloadBytes = bookmark.payloadBytes;
    }
}

void ControlCommandDoubleBuffer::FlipForTurn() noexcept {
    m_activePage ^= 1u;
    Page& newNext = m_pages[NextPageIndex()];
    newNext.count = 0u;
    newNext.payloadBytes = 0u;
}

Span<const ControlCommand> ControlCommandDoubleBuffer::ActiveTurnCommands() const noexcept {
    const Page& active = m_pages[ActivePageIndex()];
    return Span<const ControlCommand>(active.commands.Data(), active.count);
}

Span<const uint8_t> ControlCommandDoubleBuffer::ActiveTurnPayload(const ControlCommand& cmd) const noexcept {
    const Page& active = m_pages[ActivePageIndex()];
    if (cmd.payloadSize == 0u || cmd.payloadOffset > active.payloadBytes ||
        cmd.payloadSize > active.payloadBytes - cmd.payloadOffset) {
        return {};
    }
    return Span<const uint8_t>(active.payload.Data() + cmd.payloadOffset, cmd.payloadSize);
}

// ============================================================================
// PresentationTurnCoordinator
// ============================================================================

Result<void> PresentationTurnCoordinator::Initialize(const PresentationTurnConfig& config) noexcept {
    if (m_inUpdate || m_inDispatch) {
        return MakeTimeError(ErrorCode::InvalidState, "cannot re-initialize during active update or dispatch");
    }
    if (config.notificationCapacity == 0u || config.notificationCapacity > kMaxNotifications) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid notification capacity");
    }
    if (config.notificationPayloadBytes > kMaxNotificationPayloadBytes) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid notification payload capacity");
    }
    const Result<void> ctrlInit = m_controls.Initialize(config.controlConfig);
    if (ctrlInit.IsErr()) {
        return ctrlInit;
    }
    m_notificationCapacity = config.notificationCapacity;
    m_notificationPayloadCapacity = config.notificationPayloadBytes;
    m_initialized = true;
    Reset();
    return Result<void>::Success();
}

void PresentationTurnCoordinator::Reset() noexcept {
    if (m_inDispatch) {
        return;
    }
    m_inUpdate = false;
    m_inDispatch = false;
    m_published = false;
    m_activeObs = {};
    m_notificationCount = 0u;
    m_notificationPayloadBytes = 0u;
    m_controls.ClearAll();
}

Result<void> PresentationTurnCoordinator::BeginUpdateTurn(const WorldTimeObservation& obs) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "PresentationTurnCoordinator not initialized");
    }
    // Re-entrancy guard: recursive advance during Update or Dispatch returns InvalidState (time-events.md §4.2).
    if (m_inUpdate || m_inDispatch) {
        return MakeTimeError(ErrorCode::InvalidState, "re-entrant BeginUpdateTurn forbidden");
    }
    m_controls.FlipForTurn();
    m_activeObs = obs;
    m_notificationCount = 0u;
    m_notificationPayloadBytes = 0u;
    m_published = false;
    m_inUpdate = true;
    return Result<void>::Success();
}

Result<void> PresentationTurnCoordinator::StageNotification(const NotificationRecord& rec, Span<const uint8_t> payload,
                                                            QueueOverflowDetail* outOverflow) noexcept {
    if (!m_initialized || !m_inUpdate || m_published || m_inDispatch) {
        return MakeTimeError(ErrorCode::InvalidState, "notifications can only be staged before PublishTurn");
    }
    if (!CheckQueueCapacity(m_notificationCapacity, m_notificationCount, 0u, 1u)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::PresentationNotifications;
            outOverflow->requiredCount = 1u;
            outOverflow->availableCount = AvailableQueueCapacity(m_notificationCapacity, m_notificationCount, 0u);
            outOverflow->firstFailingKey = rec.factKey;
            outOverflow->firstFailingOpIndex = static_cast<uint32_t>(m_notificationCount + 1u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "presentation notification queue full");
    }
    const size_t payloadBytes = payload.Size();
    if (payloadBytes > UINT32_MAX ||
        !CheckQueueCapacity(m_notificationPayloadCapacity, m_notificationPayloadBytes, 0u, payloadBytes)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::NotificationPayload;
            outOverflow->requiredCount = payloadBytes;
            outOverflow->availableCount =
                AvailableQueueCapacity(m_notificationPayloadCapacity, m_notificationPayloadBytes, 0u);
            outOverflow->firstFailingKey = rec.factKey;
            outOverflow->firstFailingOpIndex = static_cast<uint32_t>(m_notificationCount + 1u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "presentation notification payload buffer full");
    }

    NotificationRecord stored = rec;
    stored.payloadOffset = static_cast<uint32_t>(m_notificationPayloadBytes);
    stored.payloadSize = static_cast<uint32_t>(payloadBytes);
    stored.attempted = false;
    stored.delivered = false;
    stored.faulted = false;
    stored.skippedStale = false;
    if (payloadBytes > 0u) {
        memcpy(m_notificationPayload.Data() + m_notificationPayloadBytes, payload.Data(), payloadBytes);
        m_notificationPayloadBytes += payloadBytes;
    }
    m_notifications[m_notificationCount++] = stored;
    return Result<void>::Success();
}

void PresentationTurnCoordinator::AbortUpdateTurn() noexcept {
    if (!m_inUpdate || m_inDispatch) {
        return;
    }
    m_notificationCount = 0u;
    m_notificationPayloadBytes = 0u;
    m_published = false;
    m_inUpdate = false;
}

void PresentationTurnCoordinator::SortNotificationsDeterministic() noexcept {
    // Stable in-place insertion sort (zero STL, deterministic tie-breaking preserving original enqueue order).
    for (size_t i = 1u; i < m_notificationCount; ++i) {
        const NotificationRecord key = m_notifications[i];
        size_t j = i;
        while (j > 0u && key.sortKey.Compare(m_notifications[j - 1u].sortKey) < 0) {
            m_notifications[j] = m_notifications[j - 1u];
            --j;
        }
        m_notifications[j] = key;
    }
}

Result<void> PresentationTurnCoordinator::PublishTurn() noexcept {
    if (!m_initialized || !m_inUpdate || m_inDispatch) {
        return MakeTimeError(ErrorCode::InvalidState, "PublishTurn requires active non-dispatching Update turn");
    }
    if (m_published) {
        return MakeTimeError(ErrorCode::InvalidState, "turn already published");
    }
    SortNotificationsDeterministic();
    m_published = true;
    return Result<void>::Success();
}

Result<DispatchSummary> PresentationTurnCoordinator::DispatchPublishedNotifications(LiveIdentityValidator validator,
                                                                                    NotificationCallback callback,
                                                                                    void* userData) noexcept {
    if (!m_initialized || !m_inUpdate || !m_published || m_inDispatch) {
        return MakeTimeError(ErrorCode::InvalidState,
                             "DispatchPublishedNotifications requires published non-reentrant turn");
    }

    m_inDispatch = true;
    DispatchSummary summary{};
    summary.publishedCount = m_notificationCount;
    const size_t nextControlsBefore = m_controls.NextTurnCommandCount();

    for (size_t i = 0u; i < m_notificationCount; ++i) {
        NotificationRecord& rec = m_notifications[i];
        if (rec.attempted) {
            continue;
        }

        // Re-validate live session/WorldKey/slotGen/playGen/subscriptionGen/scriptVersion at dispatch time.
        if (validator != nullptr && !validator(rec, userData)) {
            rec.skippedStale = true;
            ++summary.skippedStaleCount;
            continue;
        }

        // Record attempted BEFORE calling user code so faulted callbacks NEVER re-emit this notification.
        rec.attempted = true;
        ++summary.attemptedCount;

        if (callback == nullptr) {
            rec.delivered = true;
            ++summary.deliveredCount;
            continue;
        }

        const ControlCommandDoubleBuffer::CallbackBookmark bookmark = m_controls.CaptureNextTurnBookmark();
        const Span<const uint8_t> payloadSpan =
            rec.payloadSize > 0u ? Span<const uint8_t>(m_notificationPayload.Data() + rec.payloadOffset, rec.payloadSize)
                                 : Span<const uint8_t>{};

        const Result<void> cbResult = callback(rec, payloadSpan, *this, userData);
        if (cbResult.IsErr()) {
            // Isolate callback fault and roll back ONLY commands staged by this failing callback.
            rec.faulted = true;
            ++summary.faultedCount;
            m_controls.RollbackNextTurnTo(bookmark);
        } else {
            rec.delivered = true;
            ++summary.deliveredCount;
        }
    }

    const size_t nextControlsAfter = m_controls.NextTurnCommandCount();
    summary.deferredCommandsEnqueued =
        nextControlsAfter >= nextControlsBefore ? (nextControlsAfter - nextControlsBefore) : 0u;

    m_inDispatch = false;
    m_inUpdate = false;
    return Result<DispatchSummary>::Success(summary);
}

Result<void> PresentationTurnCoordinator::EnqueueControlForNextTurn(const ControlCommand& cmd,
                                                                    Span<const uint8_t> payload,
                                                                    QueueOverflowDetail* outOverflow) noexcept {
    return m_controls.EnqueueForNextTurn(cmd, payload, outOverflow);
}

// ============================================================================
// DeviceAdvanceLedger
// ============================================================================

void DeviceAdvanceLedger::Reset() noexcept {
    m_entryCount = 0u;
    m_groupCount = 0u;
    m_preflightRejectCount = 0u;
    m_effectiveAcceptCount = 0u;
    m_presentFailureCount = 0u;
    m_failedRebuildCount = 0u;
    m_successfulRebuildCount = 0u;
}

DeviceAdvanceLedger::Entry* DeviceAdvanceLedger::FindEntry(const DeviceAdvanceKey& key) noexcept {
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].status != DeviceAdvanceStatus::Empty && m_entries[i].key == key) {
            return &m_entries[i];
        }
    }
    return nullptr;
}

const DeviceAdvanceLedger::Entry* DeviceAdvanceLedger::FindEntry(const DeviceAdvanceKey& key) const noexcept {
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].status != DeviceAdvanceStatus::Empty && m_entries[i].key == key) {
            return &m_entries[i];
        }
    }
    return nullptr;
}

DeviceAdvanceLedger::GroupState* DeviceAdvanceLedger::FindOrCreateGroup(const DeviceGroupKey& group) noexcept {
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].occupied && m_groups[i].group == group) {
            return &m_groups[i];
        }
    }
    if (m_groupCount >= kMaxGroups) {
        return nullptr;
    }
    GroupState& gs = m_groups[m_groupCount++];
    gs = {};
    gs.group = group;
    gs.occupied = true;
    return &gs;
}

const DeviceAdvanceLedger::GroupState* DeviceAdvanceLedger::FindGroup(const DeviceGroupKey& group) const noexcept {
    for (size_t i = 0u; i < m_groupCount; ++i) {
        if (m_groups[i].occupied && m_groups[i].group == group) {
            return &m_groups[i];
        }
    }
    return nullptr;
}

Result<SubmitDecision> DeviceAdvanceLedger::EvaluateSubmission(const DeviceAdvanceKey& key,
                                                               uint64_t inputDigest) const noexcept {
    if (!key.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid DeviceAdvanceKey");
    }
    const GroupState* gs = FindGroup(key.group);
    if (gs != nullptr) {
        if (gs->isolated) {
            return Result<SubmitDecision>::Success(SubmitDecision::BlockedIsolated);
        }
        if (gs->activeDeviceEpoch > 0u && key.deviceEpoch < gs->activeDeviceEpoch) {
            return MakeTimeError(ErrorCode::VersionMismatch, "stale deviceEpoch for rebuilt group");
        }
    }
    const Entry* entry = FindEntry(key);
    if (entry == nullptr) {
        return Result<SubmitDecision>::Success(SubmitDecision::AllowRecord);
    }
    if (entry->status == DeviceAdvanceStatus::InvalidatedByLoss) {
        return MakeTimeError(ErrorCode::DeviceLost, "advance key invalidated by device loss");
    }
    if (entry->inputDigest != inputDigest) {
        // Same key, different input digest -> conflict (time-events.md §5).
        return MakeTimeError(ErrorCode::DuplicateKey, "DeviceAdvanceKey conflict with different inputDigest");
    }
    if (entry->status == DeviceAdvanceStatus::Accepted) {
        return Result<SubmitDecision>::Success(SubmitDecision::ReuseAcceptedOutput);
    }
    // RejectedBeforeSubmit with matching digest -> safe to re-record exact range.
    return Result<SubmitDecision>::Success(SubmitDecision::AllowRecord);
}

Result<void> DeviceAdvanceLedger::RecordPreflightRejected(const DeviceAdvanceKey& key, uint64_t inputDigest) noexcept {
    if (!key.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid DeviceAdvanceKey");
    }
    // Preflight group state and capacity BEFORE creating any new group entry (zero side effects on failure).
    const GroupState* existingGs = FindGroup(key.group);
    if (existingGs != nullptr) {
        if (existingGs->isolated) {
            return MakeTimeError(ErrorCode::DeviceLost, "group is isolated; rebuild required");
        }
        if (existingGs->activeDeviceEpoch > 0u && key.deviceEpoch < existingGs->activeDeviceEpoch) {
            return MakeTimeError(ErrorCode::VersionMismatch, "stale deviceEpoch");
        }
    }

    Entry* existing = FindEntry(key);
    if (existing != nullptr) {
        if (existing->status == DeviceAdvanceStatus::InvalidatedByLoss) {
            return MakeTimeError(ErrorCode::DeviceLost, "advance key invalidated by device loss");
        }
        if (existing->status == DeviceAdvanceStatus::Accepted) {
            return MakeTimeError(ErrorCode::InvalidState, "cannot mark already-accepted key as preflight rejected");
        }
        if (existing->inputDigest != inputDigest) {
            return MakeTimeError(ErrorCode::DuplicateKey, "DeviceAdvanceKey digest conflict");
        }
        existing->status = DeviceAdvanceStatus::RejectedBeforeSubmit;
        ++m_preflightRejectCount;
        return Result<void>::Success();
    }
    if (m_entryCount >= kMaxEntries) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "device advance ledger full");
    }
    GroupState* gs = FindOrCreateGroup(key.group);
    if (gs == nullptr) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "device group ledger full");
    }
    if (gs->activeDeviceEpoch == 0u) {
        gs->activeDeviceEpoch = key.deviceEpoch;
    }
    Entry& e = m_entries[m_entryCount++];
    e.key = key;
    e.inputDigest = inputDigest;
    e.acceptedSeq = 0u;
    e.completionFence = 0u;
    e.status = DeviceAdvanceStatus::RejectedBeforeSubmit;
    ++m_preflightRejectCount;
    return Result<void>::Success();
}

Result<void> DeviceAdvanceLedger::RecordAccepted(const DeviceAdvanceKey& key, uint64_t inputDigest,
                                                 uint64_t acceptedSeq, uint64_t completionFence) noexcept {
    if (!key.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid DeviceAdvanceKey");
    }
    // Preflight group state and capacity BEFORE creating any new group entry (zero side effects on failure).
    const GroupState* existingGs = FindGroup(key.group);
    if (existingGs != nullptr) {
        if (existingGs->isolated) {
            return MakeTimeError(ErrorCode::DeviceLost, "group is isolated; rebuild required");
        }
        if (existingGs->activeDeviceEpoch > 0u && key.deviceEpoch < existingGs->activeDeviceEpoch) {
            return MakeTimeError(ErrorCode::VersionMismatch, "stale deviceEpoch");
        }
    }

    Entry* existing = FindEntry(key);
    if (existing != nullptr) {
        if (existing->status == DeviceAdvanceStatus::InvalidatedByLoss) {
            return MakeTimeError(ErrorCode::DeviceLost, "advance key invalidated by device loss");
        }
        if (existing->inputDigest != inputDigest) {
            return MakeTimeError(ErrorCode::DuplicateKey, "DeviceAdvanceKey digest conflict");
        }
        if (existing->status == DeviceAdvanceStatus::Accepted) {
            // Idempotent; do not double-count effective accepts.
            return Result<void>::Success();
        }
        existing->status = DeviceAdvanceStatus::Accepted;
        existing->acceptedSeq = acceptedSeq;
        existing->completionFence = completionFence;
        ++m_effectiveAcceptCount;
        return Result<void>::Success();
    }
    if (m_entryCount >= kMaxEntries) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "device advance ledger full");
    }
    GroupState* gs = FindOrCreateGroup(key.group);
    if (gs == nullptr) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "device group ledger full");
    }
    if (gs->activeDeviceEpoch == 0u) {
        gs->activeDeviceEpoch = key.deviceEpoch;
    }
    Entry& e = m_entries[m_entryCount++];
    e.key = key;
    e.inputDigest = inputDigest;
    e.acceptedSeq = acceptedSeq;
    e.completionFence = completionFence;
    e.status = DeviceAdvanceStatus::Accepted;
    ++m_effectiveAcceptCount;
    return Result<void>::Success();
}

Result<void> DeviceAdvanceLedger::RecordPresentFailed(const DeviceAdvanceKey& key) noexcept {
    if (!key.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid DeviceAdvanceKey");
    }
    const GroupState* existingGs = FindGroup(key.group);
    if (existingGs != nullptr) {
        if (existingGs->isolated) {
            return MakeTimeError(ErrorCode::DeviceLost, "group is isolated; rebuild required");
        }
        if (existingGs->activeDeviceEpoch > 0u && key.deviceEpoch < existingGs->activeDeviceEpoch) {
            return MakeTimeError(ErrorCode::VersionMismatch, "stale deviceEpoch");
        }
    }
    Entry* existing = FindEntry(key);
    if (existing == nullptr) {
        return MakeTimeError(ErrorCode::InvalidState, "present failure requires accepted submission");
    }
    if (existing->status == DeviceAdvanceStatus::InvalidatedByLoss) {
        return MakeTimeError(ErrorCode::DeviceLost, "advance key invalidated by device loss");
    }
    if (existing->status != DeviceAdvanceStatus::Accepted) {
        return MakeTimeError(ErrorCode::InvalidState, "present failure requires accepted submission");
    }
    // Keep status == Accepted so redraw reuses output without re-dispatching.
    ++m_presentFailureCount;
    return Result<void>::Success();
}

Result<void> DeviceAdvanceLedger::RecordUnknownOrDeviceLost(const DeviceGroupKey& group,
                                                            uint64_t lostDeviceEpoch) noexcept {
    if (!group.IsValid() || lostDeviceEpoch == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid group or lostDeviceEpoch");
    }
    GroupState* gs = FindOrCreateGroup(group);
    if (gs == nullptr) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "device group ledger full");
    }
    gs->isolated = true;
    if (lostDeviceEpoch > gs->activeDeviceEpoch) {
        gs->activeDeviceEpoch = lostDeviceEpoch;
    }
    // Invalidate all entries from the lost or older device epochs.
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].key.group == group && m_entries[i].key.deviceEpoch <= lostDeviceEpoch) {
            m_entries[i].status = DeviceAdvanceStatus::InvalidatedByLoss;
        }
    }
    return Result<void>::Success();
}

Result<void> DeviceAdvanceLedger::TryRebuildGroup(const DeviceGroupKey& group, uint64_t newDeviceEpoch,
                                                  bool rebuildSucceeded) noexcept {
    if (!group.IsValid() || newDeviceEpoch == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid group or newDeviceEpoch");
    }
    const GroupState* existingGs = FindGroup(group);
    if (existingGs != nullptr && newDeviceEpoch <= existingGs->activeDeviceEpoch) {
        return MakeTimeError(ErrorCode::VersionMismatch, "rebuild requires strictly newer deviceEpoch");
    }
    GroupState* gs = FindOrCreateGroup(group);
    if (gs == nullptr) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "device group ledger full");
    }
    if (!rebuildSucceeded) {
        // First rebuild failure keeps group isolated (time-events.md §5).
        gs->isolated = true;
        ++m_failedRebuildCount;
        return MakeTimeError(ErrorCode::DeviceLost, "group rebuild failed; group remains isolated");
    }
    gs->activeDeviceEpoch = newDeviceEpoch;
    gs->isolated = false;
    gs->historicalNotificationsSuppressed = true;
    ++m_successfulRebuildCount;
    return Result<void>::Success();
}

bool DeviceAdvanceLedger::IsGroupIsolated(const DeviceGroupKey& group) const noexcept {
    const GroupState* gs = FindGroup(group);
    return gs != nullptr && gs->isolated;
}

uint64_t DeviceAdvanceLedger::ActiveGroupEpoch(const DeviceGroupKey& group) const noexcept {
    const GroupState* gs = FindGroup(group);
    return gs != nullptr ? gs->activeDeviceEpoch : 0u;
}

// ============================================================================
// DrainCompletionTracker
// ============================================================================

void DrainCompletionTracker::Reset() noexcept {
    m_count = 0u;
    m_totalDispatched = 0u;
    m_ignoredCount = 0u;
}

DrainCompletionTracker::Record* DrainCompletionTracker::FindRecord(const PlaybackRootId& id) noexcept {
    for (size_t i = 0u; i < m_count; ++i) {
        if (m_records[i].occupied && m_records[i].id == id) {
            return &m_records[i];
        }
    }
    return nullptr;
}

const DrainCompletionTracker::Record* DrainCompletionTracker::FindRecord(const PlaybackRootId& id) const noexcept {
    for (size_t i = 0u; i < m_count; ++i) {
        if (m_records[i].occupied && m_records[i].id == id) {
            return &m_records[i];
        }
    }
    return nullptr;
}

Result<void> DrainCompletionTracker::RegisterInstance(const PlaybackRootId& id) noexcept {
    if (!id.IsValid()) {
        return MakeTimeError(ErrorCode::InvalidHandle, "invalid PlaybackRootId");
    }
    if (FindRecord(id) != nullptr) {
        return Result<void>::Success();
    }
    if (m_count >= kMaxTracked) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "DrainCompletionTracker full");
    }
    Record& r = m_records[m_count++];
    r = {};
    r.id = id;
    r.occupied = true;
    return Result<void>::Success();
}

Result<void> DrainCompletionTracker::LatchDrainStep(const PlaybackRootId& id, uint64_t drainStep) noexcept {
    if (!id.IsValid() || drainStep == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid drain latch input");
    }
    Record* r = FindRecord(id);
    if (r == nullptr) {
        const Result<void> reg = RegisterInstance(id);
        if (reg.IsErr()) {
            return reg;
        }
        r = FindRecord(id);
    }
    if (!r->drained) {
        r->drained = true;
        r->firstDrainStep = drainStep;
    } else {
        // Keep earliest drain step before completion dispatch; once dispatched, firstDrainStep is immutable.
        if (!r->completionDispatched && drainStep < r->firstDrainStep) {
            r->firstDrainStep = drainStep;
        }
    }
    return Result<void>::Success();
}

void DrainCompletionTracker::CancelInstance(const PlaybackRootId& id) noexcept {
    if (!id.IsValid()) {
        return;
    }
    Record* r = FindRecord(id);
    if (r == nullptr) {
        if (RegisterInstance(id).IsErr()) {
            return;
        }
        r = FindRecord(id);
    }
    if (r != nullptr) {
        r->canceled = true;
    }
}

bool DrainCompletionTracker::TryConsumeCompletion(const PlaybackRootId& id, uint32_t liveSlotGeneration,
                                                  uint64_t livePlayGeneration, uint64_t& outFirstDrainStep) noexcept {
    outFirstDrainStep = 0u;
    Record* r = FindRecord(id);
    if (r == nullptr || !r->drained) {
        ++m_ignoredCount;
        return false;
    }
    // Reject stale summary after slot reuse or play restart.
    if (id.slotGeneration != liveSlotGeneration || id.playGeneration != livePlayGeneration) {
        ++m_ignoredCount;
        return false;
    }
    // Cancel before completion merge suppresses Complete (0 dispatches).
    if (r->canceled || r->completionDispatched) {
        ++m_ignoredCount;
        return false;
    }
    // Atomically mark dispatched BEFORE returning true (particle-runtime.md §4).
    r->completionDispatched = true;
    outFirstDrainStep = r->firstDrainStep;
    ++m_totalDispatched;
    return true;
}

void DrainCompletionTracker::NotifyDeviceRebuilt(uint64_t /*worldKey*/) noexcept {
    // Device loss and rebuild NEVER reset an already-dispatched completion flag (particle-runtime.md §4.3).
}

bool DrainCompletionTracker::IsDrained(const PlaybackRootId& id) const noexcept {
    const Record* r = FindRecord(id);
    return r != nullptr && r->drained;
}

bool DrainCompletionTracker::IsCompletionDispatched(const PlaybackRootId& id) const noexcept {
    const Record* r = FindRecord(id);
    return r != nullptr && r->completionDispatched;
}

uint64_t DrainCompletionTracker::FirstDrainStep(const PlaybackRootId& id) const noexcept {
    const Record* r = FindRecord(id);
    return (r != nullptr && r->drained) ? r->firstDrainStep : 0u;
}

} // namespace nova::presentation::time
