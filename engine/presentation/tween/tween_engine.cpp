#include "tween_engine.hpp"

#include <math.h>
#include <string.h>

namespace nova::tween {

namespace {

[[nodiscard]] bool SamePropertyAddress(const PropertyBindingKey& a, const PropertyBindingKey& b) noexcept {
    return a.target.entityHandleRaw == b.target.entityHandleRaw &&
           a.target.componentStableKey == b.target.componentStableKey && a.fieldId == b.fieldId;
}

[[nodiscard]] float Clamp01Float(float v) noexcept {
    if (!(v > 0.0f)) {
        return 0.0f;
    }
    if (v >= 1.0f) {
        return 1.0f;
    }
    return v;
}

void ApplyClampsIfNeeded(const PropertyBindingKey& binding, PropertyValue& val) noexcept {
    const bool clamp01 = (binding.flags & ToFlagBits(PropertyFlags::Clamped01)) != 0u ||
                         binding.valueType == PropertyValueType::ColorLinear;
    if (!clamp01) {
        return;
    }
    for (uint8_t ch = 0; ch < 4; ++ch) {
        if (((binding.channelMask >> ch) & 1u) != 0u) {
            val.c[ch] = Clamp01Float(val.c[ch]);
        }
    }
}

[[nodiscard]] PropertyValue MergeMaskedChannels(const PropertyValue& base, const PropertyValue& overlay,
                                                uint8_t mask) noexcept {
    PropertyValue out = base;
    for (uint8_t ch = 0; ch < 4; ++ch) {
        if (((mask >> ch) & 1u) != 0u) {
            out.c[ch] = overlay.c[ch];
        }
    }
    return out;
}

[[nodiscard]] bool NotificationLess(const NotificationEvent& a, const NotificationEvent& b) noexcept {
    if (a.domain != b.domain) {
        return static_cast<uint8_t>(a.domain) < static_cast<uint8_t>(b.domain);
    }
    const int fracCmp = CompareFractionU64(a.crossFractionNum, a.crossFractionDen, b.crossFractionNum, b.crossFractionDen);
    if (fracCmp != 0) {
        return fracCmp < 0;
    }
    if (a.createOrder != b.createOrder) {
        return a.createOrder < b.createOrder;
    }
    if (a.segmentIndex != b.segmentIndex) {
        return a.segmentIndex < b.segmentIndex;
    }
    return a.localEventIndex < b.localEventIndex;
}

void StableSortNotifications(Span<NotificationEvent> items) noexcept {
    const size_t n = items.Size();
    for (size_t i = 1; i < n; ++i) {
        NotificationEvent key = items[i];
        size_t j = i;
        while (j > 0 && NotificationLess(key, items[j - 1])) {
            items[j] = items[j - 1];
            --j;
        }
        items[j] = key;
    }
}

void MapTotalCursorToLapAndLocal(TimeNs totalCursorNs, TimeNs singleDurationNs, uint32_t repeatCount,
                                 LoopMode loopMode, uint32_t& outLapIndex, TimeNs& outLocalTimeNs,
                                 bool& outReversedOddLap, bool& outSwapYoyo, bool& outIncremental) noexcept {
    outLapIndex = 0;
    outLocalTimeNs = 0;
    outReversedOddLap = false;
    outSwapYoyo = false;
    outIncremental = (loopMode == LoopMode::Incremental);

    if (singleDurationNs <= 0) {
        return;
    }

    const bool finite = (repeatCount > 0u);
    const TimeNs maxTotal = finite ? static_cast<TimeNs>(repeatCount) * singleDurationNs : 0;
    if (finite && totalCursorNs >= maxTotal) {
        outLapIndex = repeatCount - 1u;
        outLocalTimeNs = singleDurationNs;
    } else if (totalCursorNs <= 0) {
        outLapIndex = 0;
        outLocalTimeNs = 0;
    } else {
        const uint64_t lap64 = static_cast<uint64_t>(totalCursorNs) / static_cast<uint64_t>(singleDurationNs);
        const TimeNs rem = totalCursorNs % singleDurationNs;
        outLapIndex = lap64 > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(lap64);
        outLocalTimeNs = rem;
    }

    const bool oddLap = (outLapIndex & 1u) != 0u;
    if (loopMode == LoopMode::Rewind && oddLap) {
        outReversedOddLap = true;
        outLocalTimeNs = singleDurationNs - outLocalTimeNs;
    } else if (loopMode == LoopMode::Yoyo && oddLap) {
        outSwapYoyo = true;
    }
}

} // namespace

TweenEngine::~TweenEngine() noexcept {
    Shutdown();
}

Result<void> TweenEngine::Initialize(const TweenEngineConfig& config, AllocatorContext allocator) noexcept {
    if (m_initialized) {
        Shutdown();
    }
    if (!allocator.IsValid() || config.sessionId == 0 || config.worldKey == 0 || config.maxRoots == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid TweenEngineConfig or allocator"));
    }

    m_allocator = allocator;
    m_config = config;

    m_slots = Array<SlotEntry>(allocator);
    m_roots = Array<RootRow>(allocator);
    m_segments = Array<LiveSegment>(allocator);
    m_tracks = Array<LiveTrack>(allocator);
    m_events = Array<LiveEvent>(allocator);
    m_occupancy = FlatHashMap<ChannelKey, OccupancyOwner>(allocator);
    m_additives = Array<AdditiveEntry>(allocator);
    m_customCurves = Array<CustomCurveTable>(allocator);
    m_commandQueues[0] = CommandQueueBuffer(allocator);
    m_commandQueues[1] = CommandQueueBuffer(allocator);
    m_receipts = Array<ReceiptEntry>(allocator);
    m_receiptIndex = FlatHashMap<uint64_t, uint32_t>(allocator);
    m_candidates = Array<CandidatePhase>(allocator);
    m_stagedWrites = Array<PropertyWriteItem>(allocator);
    m_stagedNotifications = Array<NotificationEvent>(allocator);
    m_retireList = Array<TweenHandle>(allocator);
    m_replaceVictimSlots = Array<uint32_t>(allocator);
    m_replaceVictimGens = Array<uint32_t>(allocator);
    m_invalidatedTargets = Array<InvalidatedTargetRecord>(allocator);

    if (config.maxBindings > UINT32_MAX / 4u || config.maxRoots > UINT32_MAX / 4u) {
        return MakeTweenError(ErrorCode::Overflow, StringView("TweenEngineConfig capacity overflows uint32"));
    }
    const uint32_t maxChannels = config.maxBindings * 4u > 16u ? config.maxBindings * 4u : 16u;
    const uint32_t maxEventPool = config.maxRoots * 4u > config.maxEventsPerPlan ? config.maxRoots * 4u
                                                                                 : config.maxEventsPerPlan;
    const uint32_t cmdCap = config.maxCommandsPerQueue > 0 ? config.maxCommandsPerQueue : 64u;
    const uint32_t receiptCap = config.maxRequestReceipts > 0 ? config.maxRequestReceipts : 64u;
    const uint32_t invalidCap = config.maxInvalidatedTargets > 0 ? config.maxInvalidatedTargets : 64u;

    bool ok = m_slots.Reserve(config.maxRoots) && m_roots.Reserve(config.maxRoots) &&
              m_segments.Reserve(config.maxSegments) && m_tracks.Reserve(config.maxBindings) &&
              m_events.Reserve(maxEventPool) && m_occupancy.Reserve(maxChannels) &&
              m_additives.Reserve(config.maxBindings) && m_customCurves.Reserve(config.maxCustomCurves) &&
              m_receipts.Reserve(receiptCap) && m_receiptIndex.Reserve(receiptCap) &&
              m_candidates.Reserve(config.maxRoots) && m_stagedWrites.Reserve(config.maxWritesPerStep) &&
              m_stagedNotifications.Reserve(config.maxNotificationsPerStep) && m_retireList.Reserve(config.maxRoots) &&
              m_replaceVictimSlots.Reserve(config.maxRoots) && m_replaceVictimGens.Reserve(config.maxRoots) &&
              m_invalidatedTargets.Reserve(invalidCap);

    for (int q = 0; ok && q < 2; ++q) {
        ok = m_commandQueues[q].commands.Reserve(cmdCap) && m_commandQueues[q].payloads.Reserve(cmdCap) &&
             m_commandQueues[q].stagedSegments.Reserve(config.maxSegments) &&
             m_commandQueues[q].stagedTracks.Reserve(config.maxBindings) &&
             m_commandQueues[q].stagedEvents.Reserve(maxEventPool);
    }

    if (!ok) {
        Shutdown();
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to preallocate TweenEngine pools"));
    }

    // Initialize slot table and intrusive freelist [0 -> 1 -> ... -> maxRoots-1 -> kInvalidIndex].
    for (uint32_t i = 0; i < config.maxRoots; ++i) {
        SlotEntry entry{};
        entry.generation = 1;
        entry.denseOrNextFree = (i + 1u < config.maxRoots) ? (i + 1u) : kInvalidIndex;
        entry.occupied = false;
        entry.exhausted = false;
        (void)m_slots.TryPushBack(entry);
    }
    m_freeSlotHead = 0;
    m_freeSlotCount = config.maxRoots;
    m_exhaustedSlotCount = 0;

    // Pre-populate backing pools so steady-state uses in-place slots with zero allocations.
    for (uint32_t i = 0; i < config.maxSegments; ++i) {
        (void)m_segments.TryPushBack(LiveSegment{});
    }
    for (uint32_t i = 0; i < config.maxBindings; ++i) {
        (void)m_tracks.TryPushBack(LiveTrack{});
    }
    for (uint32_t i = 0; i < maxEventPool; ++i) {
        (void)m_events.TryPushBack(LiveEvent{});
    }
    for (uint32_t i = 0; i < receiptCap; ++i) {
        (void)m_receipts.TryPushBack(ReceiptEntry{});
    }
    for (uint32_t i = 0; i < invalidCap; ++i) {
        (void)m_invalidatedTargets.TryPushBack(InvalidatedTargetRecord{});
    }

    m_liveSegmentCount = 0;
    m_segAllocCursor = 0;
    m_liveTrackCount = 0;
    m_trackAllocCursor = 0;
    m_liveEventCount = 0;
    m_eventAllocCursor = 0;
    m_activeAdditiveCount = 0;
    m_frontQueueIndex = 0;
    m_nextRequestId = 1;
    m_nextCreateOrder = 1;
    m_lastConsumedUpdateSequence = 0;
    m_hasConsumedAnySequence = false;
    m_receiptWriteCursor = 0;
    m_invalidatedCursor = 0;
    m_invalidatedCount = 0;
    m_inDispatch = false;
    m_totalSubmitted = 0;
    m_totalRejected = 0;
    m_totalCompleted = 0;
    m_totalDroppedNotifications = 0;
    m_initialized = true;
    return Result<void>::Success();
}

void TweenEngine::Shutdown() noexcept {
    m_slots.Reset();
    m_roots.Reset();
    m_segments.Reset();
    m_tracks.Reset();
    m_events.Reset();
    m_occupancy.Release();
    m_additives.Reset();
    m_customCurves.Reset();
    m_commandQueues[0].commands.Reset();
    m_commandQueues[0].payloads.Reset();
    m_commandQueues[0].stagedSegments.Reset();
    m_commandQueues[0].stagedTracks.Reset();
    m_commandQueues[0].stagedEvents.Reset();
    m_commandQueues[1].commands.Reset();
    m_commandQueues[1].payloads.Reset();
    m_commandQueues[1].stagedSegments.Reset();
    m_commandQueues[1].stagedTracks.Reset();
    m_commandQueues[1].stagedEvents.Reset();
    m_receipts.Reset();
    m_receiptIndex.Release();
    m_candidates.Reset();
    m_stagedWrites.Reset();
    m_stagedNotifications.Reset();
    m_retireList.Reset();
    m_replaceVictimSlots.Reset();
    m_replaceVictimGens.Reset();
    m_invalidatedTargets.Reset();
    m_initialized = false;
    m_inDispatch = false;
}

Result<CustomCurveRef> TweenEngine::RegisterCustomCurve(const CustomCurveTable& table) noexcept {
    if (!m_initialized) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("TweenEngine not initialized"));
    }
    if (!table.Validate()) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid CustomCurveTable"));
    }
    if (m_customCurves.Size() >= m_customCurves.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("custom curve registry full"));
    }
    CustomCurveTable copy = table;
    copy.version = 1;
    const uint32_t idx = static_cast<uint32_t>(m_customCurves.Size());
    if (!m_customCurves.TryPushBack(copy)) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("custom curve push failed"));
    }
    return CustomCurveRef{idx, copy.version};
}

TweenEngine::CommandQueueBuffer& TweenEngine::ActiveEnqueueBuffer() noexcept {
    // Re-entrant commands issued during notification dispatch go strictly to the back queue.
    const uint8_t targetIndex = m_inDispatch ? static_cast<uint8_t>(m_frontQueueIndex ^ 1u) : m_frontQueueIndex;
    return m_commandQueues[targetIndex];
}

ErrorCode TweenEngine::ResolveHandleChecked(TweenHandle handle, uint32_t& outDenseIndex) const noexcept {
    if (!m_initialized) {
        return ErrorCode::InvalidState;
    }
    if (!handle.IsValid()) {
        return ErrorCode::InvalidHandle;
    }
    if (handle.sessionId != m_config.sessionId || handle.worldKey != m_config.worldKey) {
        return ErrorCode::CrossContext;
    }
    if (handle.slot >= m_slots.Size()) {
        return ErrorCode::InvalidHandle;
    }
    const SlotEntry& slot = m_slots[handle.slot];
    if (!slot.occupied || slot.exhausted || slot.generation != handle.generation) {
        return ErrorCode::InvalidHandle;
    }
    const uint32_t dense = slot.denseOrNextFree;
    if (dense >= m_roots.Size()) {
        return ErrorCode::InvalidHandle;
    }
    const RootRow& row = m_roots[dense];
    if (row.slot != handle.slot || row.generation != handle.generation || row.playGeneration != handle.playGeneration) {
        return ErrorCode::InvalidHandle;
    }
    outDenseIndex = dense;
    return ErrorCode::Ok;
}

TweenEngine::ReceiptEntry* TweenEngine::FindReceipt(uint64_t requestId) noexcept {
    const uint32_t* idx = m_receiptIndex.Find(requestId);
    if (idx == nullptr || *idx >= m_receipts.Size()) {
        return nullptr;
    }
    ReceiptEntry& entry = m_receipts[*idx];
    return entry.requestId == requestId ? &entry : nullptr;
}

const TweenEngine::ReceiptEntry* TweenEngine::FindReceipt(uint64_t requestId) const noexcept {
    const uint32_t* idx = m_receiptIndex.Find(requestId);
    if (idx == nullptr || *idx >= m_receipts.Size()) {
        return nullptr;
    }
    const ReceiptEntry& entry = m_receipts[*idx];
    return entry.requestId == requestId ? &entry : nullptr;
}

const TweenEngine::ReceiptEntry* TweenEngine::FindReceiptByDedupe(uint64_t dedupeKey) const noexcept {
    if (dedupeKey == 0) {
        return nullptr;
    }
    for (size_t i = 0; i < m_receipts.Size(); ++i) {
        if (m_receipts[i].requestId != 0 && m_receipts[i].dedupeKey == dedupeKey) {
            return &m_receipts[i];
        }
    }
    return nullptr;
}

void TweenEngine::SetReceipt(uint64_t requestId, uint64_t dedupeKey, ResolveStatus status, TweenHandle handle,
                             Error error) noexcept {
    if (m_receipts.IsEmpty()) {
        return;
    }
    ReceiptEntry* existing = FindReceipt(requestId);
    if (existing != nullptr) {
        existing->status = status;
        existing->handle = handle;
        existing->error = error;
        return;
    }
    const uint32_t slotIdx = m_receiptWriteCursor;
    m_receiptWriteCursor = (m_receiptWriteCursor + 1u) % static_cast<uint32_t>(m_receipts.Size());
    if (m_receipts[slotIdx].requestId != 0) {
        (void)m_receiptIndex.TryRemove(m_receipts[slotIdx].requestId);
    }
    m_receipts[slotIdx] = ReceiptEntry{requestId, dedupeKey, status, handle, error};
    (void)m_receiptIndex.TryInsertOrAssign(requestId, slotIdx);
}

Result<RequestTicket> TweenEngine::Submit(const TweenPlan& plan, const SubmitOptions& options) noexcept {
    if (!m_initialized) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("TweenEngine not initialized"));
    }
    if (!plan.IsSealed()) {
        ++m_totalRejected;
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("TweenPlan must be sealed before Submit"));
    }
    uint64_t speedFixed = kSpeedScale;
    if (!CheckedSpeedToFixed(options.speed, speedFixed)) {
        ++m_totalRejected;
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid non-finite or negative speed"));
    }
    // Check optional idempotent dedupe key.
    if (options.requestDedupeKey != 0) {
        if (const ReceiptEntry* dup = FindReceiptByDedupe(options.requestDedupeKey); dup != nullptr) {
            return RequestTicket{m_config.sessionId, m_config.worldKey, dup->requestId};
        }
    }

    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity() || q.payloads.Size() >= q.payloads.Capacity() ||
        plan.segments.Size() > q.stagedSegments.Capacity() - q.stagedSegments.Size() ||
        plan.tracks.Size() > q.stagedTracks.Capacity() - q.stagedTracks.Size() ||
        plan.events.Size() > q.stagedEvents.Capacity() - q.stagedEvents.Size()) {
        ++m_totalRejected;
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue capacity exhausted"));
    }

    const uint64_t reqId = m_nextRequestId++;
    const uint32_t payloadIdx = static_cast<uint32_t>(q.payloads.Size());
    PendingSubmitPayload payload{};
    payload.domain = plan.domain;
    payload.loopMode = plan.loopMode;
    payload.repeatCount = plan.repeatCount;
    payload.singleDurationNs = plan.singleDurationNs;
    payload.totalDurationNs = plan.totalDurationNs;
    payload.options = options;
    payload.requestId = reqId;
    payload.segmentStart = static_cast<uint32_t>(q.stagedSegments.Size());
    payload.segmentCount = static_cast<uint32_t>(plan.segments.Size());
    payload.trackStart = static_cast<uint32_t>(q.stagedTracks.Size());
    payload.trackCount = static_cast<uint32_t>(plan.tracks.Size());
    payload.eventStart = static_cast<uint32_t>(q.stagedEvents.Size());
    payload.eventCount = static_cast<uint32_t>(plan.events.Size());

    for (size_t i = 0; i < plan.segments.Size(); ++i) {
        (void)q.stagedSegments.TryPushBack(plan.segments[i]);
    }
    for (size_t i = 0; i < plan.tracks.Size(); ++i) {
        (void)q.stagedTracks.TryPushBack(plan.tracks[i]);
    }
    for (size_t i = 0; i < plan.events.Size(); ++i) {
        (void)q.stagedEvents.TryPushBack(plan.events[i]);
    }
    (void)q.payloads.TryPushBack(payload);

    QueuedCommand cmd{};
    cmd.kind = CommandKind::Submit;
    cmd.speedFixed = speedFixed;
    cmd.submitPayloadIndex = payloadIdx;
    (void)q.commands.TryPushBack(cmd);

    SetReceipt(reqId, options.requestDedupeKey, ResolveStatus::Pending, TweenHandle{}, Error{});
    ++m_totalSubmitted;
    return RequestTicket{m_config.sessionId, m_config.worldKey, reqId};
}

Result<RequestTicket> TweenEngine::SubmitSequence(const TweenSequencePlan& sequence,
                                                  const SubmitOptions& options) noexcept {
    if (!m_initialized) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("TweenEngine not initialized"));
    }
    if (!sequence.IsSealed()) {
        ++m_totalRejected;
        return MakeTweenError(ErrorCode::InvalidArgument,
                              StringView("TweenSequencePlan must be sealed before SubmitSequence"));
    }
    return Submit(sequence.Plan(), options);
}

Result<RequestTicket> TweenEngine::SubmitGroup(const TweenGroup& group, const SubmitOptions& options) noexcept {
    if (!m_initialized) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("TweenEngine not initialized"));
    }
    if (!group.IsSealed()) {
        ++m_totalRejected;
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("TweenGroup must be sealed before SubmitGroup"));
    }
    return Submit(group.Plan(), options);
}

ResolveResult TweenEngine::Resolve(RequestTicket ticket) const noexcept {
    ResolveResult res{};
    if (!m_initialized || !ticket.IsValid()) {
        res.status = ResolveStatus::NotFound;
        res.error = MakeTweenError(ErrorCode::InvalidHandle, StringView("invalid request ticket"));
        return res;
    }
    if (ticket.sessionId != m_config.sessionId || ticket.worldKey != m_config.worldKey) {
        res.status = ResolveStatus::Failed;
        res.error = MakeTweenError(ErrorCode::CrossContext, StringView("ticket belongs to different world/session"));
        return res;
    }
    const ReceiptEntry* entry = FindReceipt(ticket.requestId);
    if (entry == nullptr) {
        res.status = ResolveStatus::NotFound;
        return res;
    }
    res.status = entry->status;
    res.handle = entry->handle;
    res.error = entry->error;
    return res;
}

Result<void> TweenEngine::Pause(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Pause rejected: invalid or stale handle"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Pause;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> TweenEngine::Resume(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Resume rejected: invalid or stale handle"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Resume;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> TweenEngine::SetSpeed(TweenHandle handle, double speed) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("SetSpeed rejected: invalid or stale handle"));
    }
    uint64_t fixed = kSpeedScale;
    if (!CheckedSpeedToFixed(speed, fixed)) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("SetSpeed rejected: invalid speed"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::SetSpeed;
    cmd.handle = handle;
    cmd.speedFixed = fixed;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> TweenEngine::SetPlaybackRate(TweenHandle handle, double playbackRate) noexcept {
    return SetSpeed(handle, playbackRate);
}

Result<void> TweenEngine::Reverse(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Reverse rejected: invalid or stale handle"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Reverse;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> TweenEngine::Seek(TweenHandle handle, TimeNs totalTimeNs) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Seek rejected: invalid or stale handle"));
    }
    const RootRow& row = m_roots[dense];
    if (totalTimeNs < 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("Seek rejected: negative time"));
    }
    if (row.repeatCount > 0u && totalTimeNs > row.totalDurationNs) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("Seek rejected: time exceeds total duration"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Seek;
    cmd.handle = handle;
    cmd.seekTimeNs = totalTimeNs;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<TweenHandle> TweenEngine::Restart(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Restart rejected: invalid or stale handle"));
    }
    if (handle.playGeneration == UINT32_MAX) {
        return MakeTweenError(ErrorCode::Overflow, StringView("Restart rejected: playGeneration exhausted"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Restart;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    TweenHandle nextHandle = handle;
    ++nextHandle.playGeneration;
    return nextHandle;
}

Result<void> TweenEngine::Stop(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Stop rejected: invalid or stale handle"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Stop;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> TweenEngine::Complete(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Complete rejected: invalid or stale handle"));
    }
    if (m_roots[dense].repeatCount == 0u) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("Complete rejected on infinite tween"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Complete;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<void> TweenEngine::Cancel(TweenHandle handle) noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Cancel rejected: invalid or stale handle"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::Cancel;
    cmd.handle = handle;
    (void)q.commands.TryPushBack(cmd);
    return Result<void>::Success();
}

Result<uint32_t> TweenEngine::StopScope(uint64_t scopeId) noexcept {
    if (!m_initialized || scopeId == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid scopeId"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    uint32_t matching = 0;
    for (size_t i = 0; i < m_roots.Size(); ++i) {
        if (m_roots[i].scopeId == scopeId) {
            ++matching;
        }
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::StopScope;
    cmd.scopeId = scopeId;
    (void)q.commands.TryPushBack(cmd);
    return matching;
}

Result<uint32_t> TweenEngine::CancelScope(uint64_t scopeId) noexcept {
    if (!m_initialized || scopeId == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid scopeId"));
    }
    CommandQueueBuffer& q = ActiveEnqueueBuffer();
    if (q.commands.Size() >= q.commands.Capacity()) {
        return MakeTweenError(ErrorCode::OutOfCapacity, StringView("command queue full"));
    }
    uint32_t matching = 0;
    for (size_t i = 0; i < m_roots.Size(); ++i) {
        if (m_roots[i].scopeId == scopeId) {
            ++matching;
        }
    }
    QueuedCommand cmd{};
    cmd.kind = CommandKind::CancelScope;
    cmd.scopeId = scopeId;
    (void)q.commands.TryPushBack(cmd);
    return matching;
}

bool TweenEngine::IsTargetInvalidated(TargetKey target) const noexcept {
    if (m_invalidatedCount == 0 || !target.IsValid()) {
        return false;
    }
    for (size_t i = 0; i < m_invalidatedTargets.Size(); ++i) {
        if (m_invalidatedTargets[i].active && m_invalidatedTargets[i].target == target) {
            return true;
        }
    }
    return false;
}

void TweenEngine::RecordInvalidatedTarget(TargetKey target) noexcept {
    if (m_invalidatedTargets.IsEmpty() || !target.IsValid()) {
        return;
    }
    if (IsTargetInvalidated(target)) {
        return;
    }
    const uint32_t idx = m_invalidatedCursor;
    m_invalidatedCursor = (m_invalidatedCursor + 1u) % static_cast<uint32_t>(m_invalidatedTargets.Size());
    if (!m_invalidatedTargets[idx].active) {
        ++m_invalidatedCount;
    }
    m_invalidatedTargets[idx] = InvalidatedTargetRecord{target, true};
}

void TweenEngine::InvalidateTarget(TargetKey target) noexcept {
    if (!m_initialized || !target.IsValid()) {
        return;
    }
    RecordInvalidatedTarget(target);
    // Immediately retire any live roots bound to this target lease (works safely even during dispatch).
    size_t i = 0;
    while (i < m_roots.Size()) {
        bool matches = (m_roots[i].ownerTarget == target);
        if (!matches) {
            for (uint32_t t = 0; t < m_roots[i].trackCount; ++t) {
                if (m_tracks[m_roots[i].trackOffset + t].binding.target == target) {
                    matches = true;
                    break;
                }
            }
        }
        if (matches) {
            const uint32_t slot = m_roots[i].slot;
            const uint32_t gen = m_roots[i].generation;
            RetireRootImmediate(slot, gen);
            // Swap-remove moved tail into index i; do not increment i.
        } else {
            ++i;
        }
    }
}

void TweenEngine::InvalidateScope(uint64_t scopeId) noexcept {
    if (!m_initialized || scopeId == 0) {
        return;
    }
    size_t i = 0;
    while (i < m_roots.Size()) {
        if (m_roots[i].scopeId == scopeId) {
            const uint32_t slot = m_roots[i].slot;
            const uint32_t gen = m_roots[i].generation;
            RetireRootImmediate(slot, gen);
        } else {
            ++i;
        }
    }
}

Result<void> TweenEngine::Clear(const PropertyBindingKey& binding, IPropertyBridge& bridge) noexcept {
    if (!m_initialized) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("TweenEngine not initialized"));
    }
    if (!binding.IsValid()) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid property binding"));
    }
    if (HasOccupancyConflict(binding, kInvalidIndex, 0)) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot clear property with active writer"));
    }
    for (size_t i = 0; i < m_additives.Size(); ++i) {
        if (m_additives[i].active && SamePropertyAddress(m_additives[i].binding, binding) &&
            (m_additives[i].binding.channelMask & binding.channelMask) != 0u) {
            return MakeTweenError(ErrorCode::InvalidState, StringView("cannot clear property with active additive"));
        }
    }
    const ErrorCode rc = bridge.ClearOverride(binding);
    if (rc != ErrorCode::Ok) {
        return MakeTweenError(rc, StringView("property bridge ClearOverride failed"));
    }
    return Result<void>::Success();
}

Result<TweenInspectInfo> TweenEngine::Inspect(TweenHandle handle) const noexcept {
    uint32_t dense = 0;
    const ErrorCode check = ResolveHandleChecked(handle, dense);
    if (check != ErrorCode::Ok) {
        return MakeTweenError(check, StringView("Inspect failed: invalid handle"));
    }
    const RootRow& row = m_roots[dense];
    TweenInspectInfo info{};
    info.handle = handle;
    info.domain = row.domain;
    info.state = row.state;
    info.direction = row.direction;
    info.loopMode = row.loopMode;
    info.conflictPolicy = row.conflictPolicy;
    info.playGeneration = row.playGeneration;
    info.repeatCount = row.repeatCount;
    info.totalTimeNs = row.totalCursorNs;
    info.singleDurationNs = row.singleDurationNs;
    info.totalDurationNs = row.totalDurationNs;
    info.speedFixed = row.speedFixed;
    info.lastUpdateSequence = row.lastUpdateSequence;
    info.scopeId = row.scopeId;

    bool revOdd = false;
    bool swapYoyo = false;
    bool inc = false;
    MapTotalCursorToLapAndLocal(row.totalCursorNs, row.singleDurationNs, row.repeatCount, row.loopMode, info.lapIndex,
                                info.localTimeNs, revOdd, swapYoyo, inc);
    return info;
}

bool TweenEngine::IsAlive(TweenHandle handle) const noexcept {
    uint32_t dense = 0;
    return ResolveHandleChecked(handle, dense) == ErrorCode::Ok;
}

Result<uint32_t> TweenEngine::ListByTarget(TargetKey target, Span<TweenHandle> outBuffer,
                                           uint32_t& outRequiredCount) const noexcept {
    outRequiredCount = 0;
    if (!m_initialized || !target.IsValid()) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid target for ListByTarget"));
    }
    uint32_t required = 0;
    for (size_t i = 0; i < m_roots.Size(); ++i) {
        const RootRow& row = m_roots[i];
        bool match = (row.ownerTarget == target);
        if (!match) {
            for (uint32_t t = 0; t < row.trackCount; ++t) {
                if (m_tracks[row.trackOffset + t].binding.target == target) {
                    match = true;
                    break;
                }
            }
        }
        if (match) {
            ++required;
        }
    }
    outRequiredCount = required;
    if (required > outBuffer.Size()) {
        return MakeTweenError(ErrorCode::BufferTooSmall, StringView("ListByTarget buffer too small"), required);
    }
    uint32_t written = 0;
    for (size_t i = 0; i < m_roots.Size(); ++i) {
        const RootRow& row = m_roots[i];
        bool match = (row.ownerTarget == target);
        if (!match) {
            for (uint32_t t = 0; t < row.trackCount; ++t) {
                if (m_tracks[row.trackOffset + t].binding.target == target) {
                    match = true;
                    break;
                }
            }
        }
        if (match) {
            outBuffer[written++] = TweenHandle{m_config.sessionId, m_config.worldKey, row.slot, row.generation,
                                               row.playGeneration, 0};
        }
    }
    return written;
}

Result<uint32_t> TweenEngine::ListByScope(uint64_t scopeId, Span<TweenHandle> outBuffer,
                                          uint32_t& outRequiredCount) const noexcept {
    outRequiredCount = 0;
    if (!m_initialized || scopeId == 0) {
        return MakeTweenError(ErrorCode::InvalidArgument, StringView("invalid scopeId for ListByScope"));
    }
    uint32_t required = 0;
    for (size_t i = 0; i < m_roots.Size(); ++i) {
        if (m_roots[i].scopeId == scopeId) {
            ++required;
        }
    }
    outRequiredCount = required;
    if (required > outBuffer.Size()) {
        return MakeTweenError(ErrorCode::BufferTooSmall, StringView("ListByScope buffer too small"), required);
    }
    uint32_t written = 0;
    for (size_t i = 0; i < m_roots.Size(); ++i) {
        const RootRow& row = m_roots[i];
        if (row.scopeId == scopeId) {
            outBuffer[written++] = TweenHandle{m_config.sessionId, m_config.worldKey, row.slot, row.generation,
                                               row.playGeneration, 0};
        }
    }
    return written;
}

bool TweenEngine::TryReserveSegmentBlock(uint32_t count, uint32_t& outOffset) noexcept {
    if (count == 0) {
        outOffset = 0;
        return true;
    }
    const uint32_t cap = static_cast<uint32_t>(m_segments.Size());
    if (count > cap - m_liveSegmentCount) {
        return false;
    }
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t start = (pass == 0) ? m_segAllocCursor : 0u;
        const uint32_t limit = (pass == 0) ? cap : m_segAllocCursor;
        uint32_t run = 0;
        for (uint32_t i = start; i < limit; ++i) {
            if (!m_segments[i].inUse) {
                ++run;
                if (run == count) {
                    const uint32_t blockStart = i + 1u - count;
                    for (uint32_t k = 0; k < count; ++k) {
                        m_segments[blockStart + k].inUse = true;
                    }
                    m_liveSegmentCount += count;
                    m_segAllocCursor = (blockStart + count) % cap;
                    outOffset = blockStart;
                    return true;
                }
            } else {
                run = 0;
            }
        }
    }
    return false;
}

void TweenEngine::ReleaseSegmentBlock(uint32_t offset, uint32_t count) noexcept {
    for (uint32_t k = 0; k < count; ++k) {
        if (offset + k < m_segments.Size() && m_segments[offset + k].inUse) {
            m_segments[offset + k] = LiveSegment{};
            --m_liveSegmentCount;
        }
    }
}

bool TweenEngine::TryReserveTrackBlock(uint32_t count, uint32_t& outOffset) noexcept {
    if (count == 0) {
        outOffset = 0;
        return true;
    }
    const uint32_t cap = static_cast<uint32_t>(m_tracks.Size());
    if (count > cap - m_liveTrackCount) {
        return false;
    }
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t start = (pass == 0) ? m_trackAllocCursor : 0u;
        const uint32_t limit = (pass == 0) ? cap : m_trackAllocCursor;
        uint32_t run = 0;
        for (uint32_t i = start; i < limit; ++i) {
            if (!m_tracks[i].inUse) {
                ++run;
                if (run == count) {
                    const uint32_t blockStart = i + 1u - count;
                    for (uint32_t k = 0; k < count; ++k) {
                        m_tracks[blockStart + k].inUse = true;
                    }
                    m_liveTrackCount += count;
                    m_trackAllocCursor = (blockStart + count) % cap;
                    outOffset = blockStart;
                    return true;
                }
            } else {
                run = 0;
            }
        }
    }
    return false;
}

void TweenEngine::ReleaseTrackBlock(uint32_t offset, uint32_t count) noexcept {
    for (uint32_t k = 0; k < count; ++k) {
        if (offset + k < m_tracks.Size() && m_tracks[offset + k].inUse) {
            m_tracks[offset + k] = LiveTrack{};
            --m_liveTrackCount;
        }
    }
}

bool TweenEngine::TryReserveEventBlock(uint32_t count, uint32_t& outOffset) noexcept {
    if (count == 0) {
        outOffset = 0;
        return true;
    }
    const uint32_t cap = static_cast<uint32_t>(m_events.Size());
    if (count > cap - m_liveEventCount) {
        return false;
    }
    for (uint32_t pass = 0; pass < 2; ++pass) {
        uint32_t start = (pass == 0) ? m_eventAllocCursor : 0u;
        const uint32_t limit = (pass == 0) ? cap : m_eventAllocCursor;
        uint32_t run = 0;
        for (uint32_t i = start; i < limit; ++i) {
            if (!m_events[i].inUse) {
                ++run;
                if (run == count) {
                    const uint32_t blockStart = i + 1u - count;
                    for (uint32_t k = 0; k < count; ++k) {
                        m_events[blockStart + k].inUse = true;
                    }
                    m_liveEventCount += count;
                    m_eventAllocCursor = (blockStart + count) % cap;
                    outOffset = blockStart;
                    return true;
                }
            } else {
                run = 0;
            }
        }
    }
    return false;
}

void TweenEngine::ReleaseEventBlock(uint32_t offset, uint32_t count) noexcept {
    for (uint32_t k = 0; k < count; ++k) {
        if (offset + k < m_events.Size() && m_events[offset + k].inUse) {
            m_events[offset + k] = LiveEvent{};
            --m_liveEventCount;
        }
    }
}

uint32_t TweenEngine::FreeSlotCount() const noexcept {
    return m_freeSlotCount;
}

uint32_t TweenEngine::FreeSegmentContiguousMax() const noexcept {
    return static_cast<uint32_t>(m_segments.Size()) - m_liveSegmentCount;
}

uint32_t TweenEngine::FreeTrackContiguousMax() const noexcept {
    return static_cast<uint32_t>(m_tracks.Size()) - m_liveTrackCount;
}

uint32_t TweenEngine::FreeEventContiguousMax() const noexcept {
    return static_cast<uint32_t>(m_events.Size()) - m_liveEventCount;
}

void TweenEngine::ReleaseOccupancyForRoot(uint32_t slot, uint32_t generation) noexcept {
    if (slot >= m_slots.Size() || !m_slots[slot].occupied || m_slots[slot].generation != generation) {
        return;
    }
    const uint32_t dense = m_slots[slot].denseOrNextFree;
    if (dense >= m_roots.Size()) {
        return;
    }
    const RootRow& row = m_roots[dense];
    if (row.conflictPolicy == ConflictPolicy::Additive) {
        return;
    }
    for (uint32_t t = 0; t < row.trackCount; ++t) {
        const PropertyBindingKey& b = m_tracks[row.trackOffset + t].binding;
        for (uint8_t ch = 0; ch < 4; ++ch) {
            if (((b.channelMask >> ch) & 1u) != 0u) {
                ChannelKey ck{b.target.entityHandleRaw, b.target.componentStableKey, b.fieldId, ch, {}};
                const OccupancyOwner* owner = m_occupancy.Find(ck);
                if (owner != nullptr && owner->rootSlot == slot && owner->rootGeneration == generation) {
                    (void)m_occupancy.TryRemove(ck);
                }
            }
        }
    }
}

void TweenEngine::ReleaseAdditiveForRoot(uint32_t slot, uint32_t generation) noexcept {
    size_t i = 0;
    while (i < m_additives.Size()) {
        if (m_additives[i].rootSlot == slot && m_additives[i].rootGeneration == generation) {
            SwapRemoveResult sr{};
            (void)m_additives.TrySwapRemove(i, sr);
            if (m_activeAdditiveCount > 0) {
                --m_activeAdditiveCount;
            }
        } else {
            ++i;
        }
    }
}

bool TweenEngine::HasOccupancyConflict(const PropertyBindingKey& binding, uint32_t ignoreSlot,
                                       uint32_t ignoreGen) const noexcept {
    for (uint8_t ch = 0; ch < 4; ++ch) {
        if (((binding.channelMask >> ch) & 1u) != 0u) {
            ChannelKey ck{binding.target.entityHandleRaw, binding.target.componentStableKey, binding.fieldId, ch, {}};
            const OccupancyOwner* owner = m_occupancy.Find(ck);
            if (owner != nullptr && !(owner->rootSlot == ignoreSlot && owner->rootGeneration == ignoreGen)) {
                return true;
            }
        }
    }
    return false;
}

void TweenEngine::RecomputeAdditiveProperty(const PropertyBindingKey& binding, IPropertyBridge& bridge) noexcept {
    if (!binding.IsValid() || IsTargetInvalidated(binding.target) || bridge.ValidateTarget(binding) != ErrorCode::Ok) {
        return;
    }
    PropertyValue base{};
    if (bridge.ReadAbsolute(binding, base) != ErrorCode::Ok) {
        return;
    }
    PropertyValue combined = base;
    uint64_t lastOrder = 0;
    for (size_t pass = 0; pass < m_additives.Size(); ++pass) {
        uint64_t minOrder = UINT64_MAX;
        size_t minIdx = m_additives.Size();
        for (size_t a = 0; a < m_additives.Size(); ++a) {
            if (m_additives[a].active && SamePropertyAddress(m_additives[a].binding, binding) &&
                m_additives[a].createOrder > lastOrder && m_additives[a].createOrder < minOrder) {
                minOrder = m_additives[a].createOrder;
                minIdx = a;
            }
        }
        if (minIdx == m_additives.Size()) {
            break;
        }
        lastOrder = minOrder;
        const AdditiveEntry& ae = m_additives[minIdx];
        for (uint8_t ch = 0; ch < 4; ++ch) {
            if (((ae.binding.channelMask >> ch) & 1u) != 0u) {
                combined.c[ch] += ae.currentOffset.c[ch];
            }
        }
    }
    ApplyClampsIfNeeded(binding, combined);
    PropertyWriteItem wi{};
    wi.binding = binding;
    wi.value = combined;
    wi.absoluteBase = base;
    wi.writesAbsolute = false;
    (void)bridge.ApplyWrites(Span<const PropertyWriteItem>(&wi, 1));
}

// Exact swap-remove retirement per tween.md §3.
void TweenEngine::RetireRootImmediate(uint32_t slot, uint32_t generation, IPropertyBridge* bridge) noexcept {
    if (slot >= m_slots.Size()) {
        return;
    }
    SlotEntry& slotEntry = m_slots[slot];
    if (!slotEntry.occupied || slotEntry.exhausted || slotEntry.generation != generation) {
        return;
    }
    const uint32_t dense = slotEntry.denseOrNextFree;
    if (dense >= m_roots.Size()) {
        return;
    }
    const RootRow victim = m_roots[dense];
    if (victim.slot != slot || victim.generation != generation) {
        return;
    }

    const bool wasAdditive = (victim.conflictPolicy == ConflictPolicy::Additive);
    PropertyBindingKey additiveBindings[8]{};
    uint32_t additiveBindingCount = 0;
    if (wasAdditive && bridge != nullptr) {
        for (uint32_t t = 0; t < victim.trackCount && additiveBindingCount < 8u; ++t) {
            additiveBindings[additiveBindingCount++] = m_tracks[victim.trackOffset + t].binding;
        }
    }

    ReleaseOccupancyForRoot(slot, generation);
    ReleaseAdditiveForRoot(slot, generation);
    ReleaseSegmentBlock(victim.segmentOffset, victim.segmentCount);
    ReleaseTrackBlock(victim.trackOffset, victim.trackCount);
    ReleaseEventBlock(victim.eventOffset, victim.eventCount);

    const uint32_t last = static_cast<uint32_t>(m_roots.Size() - 1u);
    if (dense != last) {
        m_roots[dense] = m_roots[last];
        const uint32_t movedSlot = m_roots[dense].slot;
        m_slots[movedSlot].denseOrNextFree = dense;
    }
    m_roots.PopBack();

    slotEntry.occupied = false;
    if (slotEntry.generation < kMaxGeneration) {
        ++slotEntry.generation;
        slotEntry.denseOrNextFree = m_freeSlotHead;
        m_freeSlotHead = slot;
        ++m_freeSlotCount;
    } else {
        slotEntry.exhausted = true;
        slotEntry.denseOrNextFree = kInvalidIndex;
        ++m_exhaustedSlotCount;
    }

    if (wasAdditive && bridge != nullptr) {
        for (uint32_t i = 0; i < additiveBindingCount; ++i) {
            RecomputeAdditiveProperty(additiveBindings[i], *bridge);
        }
    }
}

void TweenEngine::ExecuteSubmitCommand(const PendingSubmitPayload& payload, const CommandQueueBuffer& srcQueue,
                                       const StepClock& clock, IPropertyBridge& bridge) noexcept {
    (void)clock;
    auto rejectSubmit = [&](ErrorCode code, StringView msg) noexcept {
        ++m_totalRejected;
        SetReceipt(payload.requestId, payload.options.requestDedupeKey, ResolveStatus::Failed, TweenHandle{},
                   MakeTweenError(code, msg));
    };

    // 1. Validate all track target leases, layout generations, and custom curve leases up front.
    for (uint32_t t = 0; t < payload.trackCount; ++t) {
        const CompiledTrack& trk = srcQueue.stagedTracks[payload.trackStart + t];
        if (IsTargetInvalidated(trk.binding.target)) {
            rejectSubmit(ErrorCode::StaleLease, StringView("target lease already invalidated"));
            return;
        }
        const ErrorCode valRc = bridge.ValidateTarget(trk.binding);
        if (valRc != ErrorCode::Ok) {
            rejectSubmit(valRc, StringView("target validation or layout check failed"));
            return;
        }
    }
    for (uint32_t s = 0; s < payload.segmentCount; ++s) {
        const CompiledSegment& seg = srcQueue.stagedSegments[payload.segmentStart + s];
        if (seg.ease == EaseType::CustomCurve) {
            if (seg.customCurve.curveIndex >= m_customCurves.Size() ||
                m_customCurves[seg.customCurve.curveIndex].version != seg.customCurve.version) {
                rejectSubmit(ErrorCode::VersionMismatch, StringView("custom curve version mismatch"));
                return;
            }
        }
    }

    // 2. Check occupancy conflicts according to ConflictPolicy BEFORE mutating anything.
    m_replaceVictimSlots.Clear();
    m_replaceVictimGens.Clear();

    if (payload.options.conflictPolicy == ConflictPolicy::Reject) {
        for (uint32_t t = 0; t < payload.trackCount; ++t) {
            const CompiledTrack& trk = srcQueue.stagedTracks[payload.trackStart + t];
            if (HasOccupancyConflict(trk.binding, kInvalidIndex, 0)) {
                rejectSubmit(ErrorCode::AlreadyExists, StringView("property channel already occupied"));
                return;
            }
        }
    } else if (payload.options.conflictPolicy == ConflictPolicy::Replace) {
        for (uint32_t t = 0; t < payload.trackCount; ++t) {
            const CompiledTrack& trk = srcQueue.stagedTracks[payload.trackStart + t];
            for (uint8_t ch = 0; ch < 4; ++ch) {
                if (((trk.binding.channelMask >> ch) & 1u) != 0u) {
                    ChannelKey ck{trk.binding.target.entityHandleRaw, trk.binding.target.componentStableKey,
                                  trk.binding.fieldId, ch, {}};
                    const OccupancyOwner* owner = m_occupancy.Find(ck);
                    if (owner != nullptr) {
                        bool alreadyListed = false;
                        for (size_t v = 0; v < m_replaceVictimSlots.Size(); ++v) {
                            if (m_replaceVictimSlots[v] == owner->rootSlot &&
                                m_replaceVictimGens[v] == owner->rootGeneration) {
                                alreadyListed = true;
                                break;
                            }
                        }
                        if (!alreadyListed) {
                            (void)m_replaceVictimSlots.TryPushBack(owner->rootSlot);
                            (void)m_replaceVictimGens.TryPushBack(owner->rootGeneration);
                        }
                    }
                }
            }
        }
    } else if (payload.options.conflictPolicy == ConflictPolicy::Additive) {
        if (m_additives.Size() + payload.trackCount > m_additives.Capacity()) {
            rejectSubmit(ErrorCode::OutOfCapacity, StringView("additive contributor pool full"));
            return;
        }
    }

    // 3. Atomic preflight: per tween.md §3, Replace MUST reserve ALL new slots & storage
    // BEFORE stopping overlapping old roots. If capacity is lacking (even by 1 slot),
    // old roots continue untouched!
    if (m_freeSlotCount == 0 || m_freeSlotHead == kInvalidIndex || m_roots.Size() >= m_roots.Capacity()) {
        rejectSubmit(ErrorCode::OutOfCapacity, StringView("root slot pool exhausted"));
        return;
    }

    uint32_t segOffset = 0;
    if (!TryReserveSegmentBlock(payload.segmentCount, segOffset)) {
        rejectSubmit(ErrorCode::OutOfCapacity, StringView("segment pool exhausted"));
        return;
    }
    uint32_t trkOffset = 0;
    if (!TryReserveTrackBlock(payload.trackCount, trkOffset)) {
        ReleaseSegmentBlock(segOffset, payload.segmentCount);
        rejectSubmit(ErrorCode::OutOfCapacity, StringView("track/binding pool exhausted"));
        return;
    }
    uint32_t evtOffset = 0;
    if (!TryReserveEventBlock(payload.eventCount, evtOffset)) {
        ReleaseTrackBlock(trkOffset, payload.trackCount);
        ReleaseSegmentBlock(segOffset, payload.segmentCount);
        rejectSubmit(ErrorCode::OutOfCapacity, StringView("event pool exhausted"));
        return;
    }

    // Check write-set headroom (must fit all live tracks after commit).
    uint32_t victimTrackCount = 0;
    for (size_t v = 0; v < m_replaceVictimSlots.Size(); ++v) {
        const uint32_t vSlot = m_replaceVictimSlots[v];
        if (vSlot < m_slots.Size() && m_slots[vSlot].occupied &&
            m_slots[vSlot].generation == m_replaceVictimGens[v]) {
            victimTrackCount += m_roots[m_slots[vSlot].denseOrNextFree].trackCount;
        }
    }
    const uint32_t projectedLiveTracks = m_liveTrackCount - victimTrackCount;
    if (projectedLiveTracks > m_stagedWrites.Capacity()) {
        ReleaseEventBlock(evtOffset, payload.eventCount);
        ReleaseTrackBlock(trkOffset, payload.trackCount);
        ReleaseSegmentBlock(segOffset, payload.segmentCount);
        rejectSubmit(ErrorCode::OutOfCapacity, StringView("step write buffer capacity exceeded"));
        return;
    }

    // 4. Capture start absolute values (excluding additive offsets) BEFORE stopping victims.
    for (uint32_t t = 0; t < payload.trackCount; ++t) {
        const CompiledTrack& srcTrack = srcQueue.stagedTracks[payload.trackStart + t];
        PropertyValue captured{};
        const ErrorCode readRc = bridge.ReadAbsolute(srcTrack.binding, captured);
        if (readRc != ErrorCode::Ok) {
            ReleaseEventBlock(evtOffset, payload.eventCount);
            ReleaseTrackBlock(trkOffset, payload.trackCount);
            ReleaseSegmentBlock(segOffset, payload.segmentCount);
            rejectSubmit(readRc, StringView("failed to capture absolute start value"));
            return;
        }
        LiveTrack& dstTrack = m_tracks[trkOffset + t];
        dstTrack.binding = srcTrack.binding;
        dstTrack.capturedBase = captured;
        dstTrack.segmentOffset = segOffset + srcTrack.segmentOffset;
        dstTrack.segmentCount = srcTrack.segmentCount;
        dstTrack.segmentCursor = 0;
        dstTrack.inUse = true;
    }

    // 5. Commit point! First pop free slot for the new root.
    const uint32_t newSlot = m_freeSlotHead;
    SlotEntry& slotEntry = m_slots[newSlot];
    m_freeSlotHead = slotEntry.denseOrNextFree;
    --m_freeSlotCount;

    const uint32_t newDense = static_cast<uint32_t>(m_roots.Size());
    slotEntry.occupied = true;
    slotEntry.denseOrNextFree = newDense;
    const uint32_t newGen = slotEntry.generation;

    // Copy segments and events into reserved blocks.
    for (uint32_t s = 0; s < payload.segmentCount; ++s) {
        const CompiledSegment& srcSeg = srcQueue.stagedSegments[payload.segmentStart + s];
        LiveSegment& dstSeg = m_segments[segOffset + s];
        dstSeg.binding = srcSeg.binding;
        dstSeg.kind = srcSeg.kind;
        dstSeg.fromValue = srcSeg.fromValue;
        dstSeg.toValue = srcSeg.toValue;
        dstSeg.deltaValue = srcSeg.deltaValue;
        dstSeg.control1 = srcSeg.control1;
        dstSeg.control2 = srcSeg.control2;
        dstSeg.jumpHeight = srcSeg.jumpHeight;
        dstSeg.punchFrequency = srcSeg.punchFrequency;
        dstSeg.shakeVibrato = srcSeg.shakeVibrato;
        dstSeg.shakeSeed = srcSeg.shakeSeed;
        dstSeg.startNs = srcSeg.startNs;
        dstSeg.endNs = srcSeg.endNs;
        dstSeg.ease = srcSeg.ease;
        dstSeg.customCurve = srcSeg.customCurve;
        dstSeg.cubicBezierEase = srcSeg.cubicBezierEase;
        dstSeg.declarationOrder = srcSeg.declarationOrder;
        dstSeg.prevOnTrackOffset = (srcSeg.prevOnTrackIndex == kInvalidIndex) ? kInvalidIndex
                                                                              : (segOffset + srcSeg.prevOnTrackIndex);
        dstSeg.startsFromCaptured = srcSeg.startsFromCaptured;
        dstSeg.reverseTime = srcSeg.reverseTime;
        dstSeg.inUse = true;
    }
    for (uint32_t e = 0; e < payload.eventCount; ++e) {
        const CompiledEvent& srcEv = srcQueue.stagedEvents[payload.eventStart + e];
        LiveEvent& dstEv = m_events[evtOffset + e];
        dstEv.timeNs = srcEv.timeNs;
        dstEv.callbackTag = srcEv.callbackTag;
        dstEv.declarationOrder = srcEv.declarationOrder;
        dstEv.segmentIndex = srcEv.segmentIndex;
        dstEv.kind = srcEv.kind;
        dstEv.inUse = true;
    }

    uint64_t speedFixed = kSpeedScale;
    (void)CheckedSpeedToFixed(payload.options.speed, speedFixed);

    RootRow row{};
    row.slot = newSlot;
    row.generation = newGen;
    row.playGeneration = 1;
    row.createOrder = m_nextCreateOrder++;
    row.scopeId = payload.options.scopeId;
    row.ownerTarget = payload.options.ownerTarget.IsValid()
                          ? payload.options.ownerTarget
                          : (payload.trackCount > 0 ? m_tracks[trkOffset].binding.target : TargetKey{});
    row.domain = payload.domain;
    row.loopMode = payload.loopMode;
    row.conflictPolicy = payload.options.conflictPolicy;
    row.state = TweenState::Active;
    row.direction = PlaybackDirection::Forward;
    row.activated = false;
    row.justResetThisStep = false;
    row.completeRequested = false;
    row.pendingRetire = false;
    row.zeroDuration = (payload.singleDurationNs == 0);
    row.repeatCount = payload.repeatCount;
    row.totalCursorNs = 0;
    row.singleDurationNs = payload.singleDurationNs;
    row.totalDurationNs = payload.totalDurationNs;
    row.speedFixed = speedFixed;
    row.speedRemainder = 0;
    row.lastUpdateSequence = 0;
    row.onStartTag = payload.options.onStartTag;
    row.onCompleteTag = payload.options.onCompleteTag;
    row.segmentOffset = segOffset;
    row.segmentCount = payload.segmentCount;
    row.trackOffset = trkOffset;
    row.trackCount = payload.trackCount;
    row.eventOffset = evtOffset;
    row.eventCount = payload.eventCount;

    for (uint32_t t = 0; t < payload.trackCount; ++t) {
        m_tracks[trkOffset + t].rootSlot = newSlot;
        m_tracks[trkOffset + t].rootGeneration = newGen;
    }
    (void)m_roots.TryPushBack(row);

    // 6. Stop overlapping Replace victims (releasing all of their channels too) AFTER new root is reserved.
    if (payload.options.conflictPolicy == ConflictPolicy::Replace) {
        for (size_t v = 0; v < m_replaceVictimSlots.Size(); ++v) {
            RetireRootImmediate(m_replaceVictimSlots[v], m_replaceVictimGens[v]);
        }
    }

    // 7. Register channel occupancy or additive entries for the new root.
    if (payload.options.conflictPolicy == ConflictPolicy::Additive) {
        for (uint32_t t = 0; t < payload.trackCount; ++t) {
            AdditiveEntry add{};
            add.binding = m_tracks[trkOffset + t].binding;
            add.rootSlot = newSlot;
            add.rootGeneration = newGen;
            add.createOrder = row.createOrder;
            add.currentOffset = PropertyValue{};
            add.active = true;
            (void)m_additives.TryPushBack(add);
            ++m_activeAdditiveCount;
        }
    } else {
        for (uint32_t t = 0; t < payload.trackCount; ++t) {
            const PropertyBindingKey& b = m_tracks[trkOffset + t].binding;
            for (uint8_t ch = 0; ch < 4; ++ch) {
                if (((b.channelMask >> ch) & 1u) != 0u) {
                    ChannelKey ck{b.target.entityHandleRaw, b.target.componentStableKey, b.fieldId, ch, {}};
                    (void)m_occupancy.TryInsertOrAssign(ck, OccupancyOwner{newSlot, newGen});
                }
            }
        }
    }

    const TweenHandle newHandle{m_config.sessionId, m_config.worldKey, newSlot, newGen, 1u, 0u};
    SetReceipt(payload.requestId, payload.options.requestDedupeKey, ResolveStatus::Succeeded, newHandle, Error{});
}

void TweenEngine::ExecuteControlCommand(const QueuedCommand& cmd, const StepClock& clock,
                                        IPropertyBridge& bridge) noexcept {
    (void)clock;
    if (cmd.kind == CommandKind::StopScope) {
        size_t i = 0;
        while (i < m_roots.Size()) {
            if (m_roots[i].scopeId == cmd.scopeId) {
                RetireRootImmediate(m_roots[i].slot, m_roots[i].generation);
            } else {
                ++i;
            }
        }
        return;
    }
    if (cmd.kind == CommandKind::CancelScope) {
        size_t i = 0;
        while (i < m_roots.Size()) {
            if (m_roots[i].scopeId == cmd.scopeId) {
                const RootRow& r = m_roots[i];
                for (uint32_t t = 0; t < r.trackCount; ++t) {
                    (void)bridge.ClearOverride(m_tracks[r.trackOffset + t].binding);
                }
                RetireRootImmediate(r.slot, r.generation);
            } else {
                ++i;
            }
        }
        return;
    }

    uint32_t dense = 0;
    if (ResolveHandleChecked(cmd.handle, dense) != ErrorCode::Ok) {
        return;
    }
    RootRow& row = m_roots[dense];

    switch (cmd.kind) {
        case CommandKind::Pause:
            if (row.state == TweenState::Active) {
                row.state = TweenState::Paused;
            }
            break;
        case CommandKind::Resume:
            if (row.state == TweenState::Paused) {
                row.state = TweenState::Active;
            }
            break;
        case CommandKind::SetSpeed:
            row.speedFixed = cmd.speedFixed;
            break;
        case CommandKind::Reverse:
            row.direction = (row.direction == PlaybackDirection::Forward) ? PlaybackDirection::Reverse
                                                                          : PlaybackDirection::Forward;
            break;
        case CommandKind::Seek:
            if (cmd.seekTimeNs >= 0 && (row.repeatCount == 0u || cmd.seekTimeNs <= row.totalDurationNs)) {
                row.totalCursorNs = cmd.seekTimeNs;
                row.speedRemainder = 0;
                row.activated = true;
                row.justResetThisStep = true;
            }
            break;
        case CommandKind::Restart:
            // Increments playGeneration (invalidating stale notifications), resets to captured start, forward.
            if (row.playGeneration < UINT32_MAX) {
                ++row.playGeneration;
            }
            row.totalCursorNs = 0;
            row.speedRemainder = 0;
            row.direction = PlaybackDirection::Forward;
            row.state = TweenState::Active;
            row.activated = false;
            row.justResetThisStep = true;
            break;
        case CommandKind::Stop:
            // Keeps current absolute value (and removes own additive delta if additive); does NOT emit complete.
            RetireRootImmediate(row.slot, row.generation, &bridge);
            break;
        case CommandKind::Complete:
            if (row.repeatCount > 0u) {
                row.completeRequested = true;
            }
            break;
        case CommandKind::Cancel:
            // Revokes this root's override; does NOT emit complete.
            for (uint32_t t = 0; t < row.trackCount; ++t) {
                (void)bridge.ClearOverride(m_tracks[row.trackOffset + t].binding);
            }
            RetireRootImmediate(row.slot, row.generation, &bridge);
            break;
        case CommandKind::Submit:
        case CommandKind::StopScope:
        case CommandKind::CancelScope:
            break;
    }
}

Result<void> TweenEngine::CommitPending(IPropertyBridge& bridge) noexcept {
    if (!m_initialized || m_inDispatch) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("invalid tween command boundary"));
    }
    StepClock clock{};
    clock.sessionId = m_config.sessionId;
    clock.worldKey = m_config.worldKey;
    CommitQueuedCommands(clock, bridge);
    return {};
}

void TweenEngine::CommitQueuedCommands(const StepClock& clock, IPropertyBridge& bridge) noexcept {
    CommandQueueBuffer& q = m_commandQueues[m_frontQueueIndex];
    for (size_t i = 0; i < q.commands.Size(); ++i) {
        const QueuedCommand& cmd = q.commands[i];
        if (cmd.kind == CommandKind::Submit) {
            ExecuteSubmitCommand(q.payloads[cmd.submitPayloadIndex], q, clock, bridge);
        } else {
            ExecuteControlCommand(cmd, clock, bridge);
        }
    }
    q.Clear();
}

PropertyValue TweenEngine::EvaluateSegmentValue(const LiveSegment& seg, const PropertyValue& baseVal, uint32_t lapIndex,
                                                TimeNs localTimeNs, bool swapYoyo, bool incremental,
                                                bool reverseTime) const noexcept {
    const TimeNs dur = seg.endNs - seg.startNs;
    double rawT = 1.0;
    if (dur > 0) {
        if (localTimeNs <= seg.startNs) {
            rawT = 0.0;
        } else if (localTimeNs >= seg.endNs) {
            rawT = 1.0;
        } else {
            rawT = static_cast<double>(localTimeNs - seg.startNs) / static_cast<double>(dur);
        }
    } else {
        rawT = reverseTime ? (localTimeNs < seg.startNs ? 0.0 : 1.0) : (localTimeNs >= seg.startNs ? 1.0 : 0.0);
    }

    if (seg.reverseTime) {
        rawT = 1.0 - rawT;
    }

    const CustomCurveTable* curvePtr = nullptr;
    if (seg.ease == EaseType::CustomCurve && seg.customCurve.curveIndex < m_customCurves.Size()) {
        curvePtr = &m_customCurves[seg.customCurve.curveIndex];
    }
    const CubicBezierEaseParams* bezierPtr =
        (seg.ease == EaseType::CubicBezier) ? &seg.cubicBezierEase : nullptr;
    const double eased = EvaluateEase(seg.ease, rawT, curvePtr, bezierPtr);

    PropertyValue startVal = baseVal;
    PropertyValue endVal = baseVal;

    switch (seg.kind) {
        case SegmentKind::FromTo:
            startVal = seg.fromValue;
            endVal = seg.toValue;
            break;
        case SegmentKind::To:
            startVal = baseVal;
            endVal = seg.toValue;
            break;
        case SegmentKind::By:
            startVal = baseVal;
            for (uint8_t ch = 0; ch < 4; ++ch) {
                endVal.c[ch] = startVal.c[ch] + seg.deltaValue.c[ch];
            }
            break;
        case SegmentKind::QuadraticBezier: {
            const Vec2 p0 = swapYoyo ? Vec2(seg.toValue.c[0], seg.toValue.c[1])
                                     : Vec2(seg.fromValue.c[0], seg.fromValue.c[1]);
            const Vec2 p2 = swapYoyo ? Vec2(seg.fromValue.c[0], seg.fromValue.c[1])
                                     : Vec2(seg.toValue.c[0], seg.toValue.c[1]);
            const Vec2 p = EvaluateQuadraticBezier(p0, seg.control1, p2, eased);
            return PropertyValue::Vec2Val(p);
        }
        case SegmentKind::CubicBezier: {
            const Vec2 p0 = swapYoyo ? Vec2(seg.toValue.c[0], seg.toValue.c[1])
                                     : Vec2(seg.fromValue.c[0], seg.fromValue.c[1]);
            const Vec2 p3 = swapYoyo ? Vec2(seg.fromValue.c[0], seg.fromValue.c[1])
                                     : Vec2(seg.toValue.c[0], seg.toValue.c[1]);
            const Vec2 p1 = swapYoyo ? seg.control2 : seg.control1;
            const Vec2 p2 = swapYoyo ? seg.control1 : seg.control2;
            const Vec2 p = EvaluateCubicBezier(p0, p1, p2, p3, eased);
            return PropertyValue::Vec2Val(p);
        }
        case SegmentKind::Jump: {
            const PropertyValue a = swapYoyo ? seg.toValue : seg.fromValue;
            const PropertyValue b = swapYoyo ? seg.fromValue : seg.toValue;
            const float x = static_cast<float>(static_cast<double>(a.c[0]) +
                                               (static_cast<double>(b.c[0]) - static_cast<double>(a.c[0])) * eased);
            const float yBase = static_cast<float>(static_cast<double>(a.c[1]) +
                                                   (static_cast<double>(b.c[1]) - static_cast<double>(a.c[1])) * eased);
            const float jump = EvaluateJumpOffset(seg.jumpHeight, rawT);
            return PropertyValue::Vec2Val(x, yBase + jump);
        }
        case SegmentKind::Punch: {
            const Vec2 off = EvaluatePunchOffset(Vec2(seg.deltaValue.c[0], seg.deltaValue.c[1]), seg.punchFrequency,
                                                 rawT);
            PropertyValue out = baseVal;
            out.c[0] += off.x;
            out.c[1] += off.y;
            return out;
        }
        case SegmentKind::Shake: {
            const Vec2 off = EvaluateShakeOffset(Vec2(seg.deltaValue.c[0], seg.deltaValue.c[1]), seg.shakeVibrato,
                                                 seg.shakeSeed, lapIndex, rawT);
            PropertyValue out = baseVal;
            out.c[0] += off.x;
            out.c[1] += off.y;
            return out;
        }
    }

    if (swapYoyo) {
        const PropertyValue tmp = startVal;
        startVal = endVal;
        endVal = tmp;
    }

    const bool shortestArc = (seg.binding.flags & ToFlagBits(PropertyFlags::RotationShortestArc)) != 0u;
    const double factor = incremental ? (static_cast<double>(lapIndex) + eased) : eased;

    PropertyValue out = startVal;
    for (uint8_t ch = 0; ch < 4; ++ch) {
        if (((seg.binding.channelMask >> ch) & 1u) != 0u) {
            if (shortestArc && !incremental) {
                out.c[ch] = LerpAngleShortestArc(startVal.c[ch], endVal.c[ch], factor);
            } else {
                const double a = static_cast<double>(startVal.c[ch]);
                const double b = static_cast<double>(endVal.c[ch]);
                // Subtraction can lose b even in double when the endpoints have very different scales.
                out.c[ch] = factor == 1.0 ? endVal.c[ch] : static_cast<float>(a + (b - a) * factor);
            }
        }
    }
    return out;
}

PropertyValue TweenEngine::EvaluateTrackAt(const RootRow& root, const LiveTrack& track, uint32_t lapIndex,
                                           TimeNs localTimeNs, bool reversedOddLap, bool swapYoyo,
                                           bool incremental) const noexcept {
    if (track.segmentCount == 0) {
        return track.capturedBase;
    }

    // Resolve the chain of base values up to the target segment so direct Seek into a continuation
    // segment (e.g. Append(To(...)) after Insert(FromTo(...))) evaluates from the prior segment's end!
    auto resolveSegmentBase = [&](uint32_t localIdx) noexcept -> PropertyValue {
        PropertyValue cur = track.capturedBase;
        for (uint32_t k = 0; k < localIdx; ++k) {
            const LiveSegment& prev = m_segments[track.segmentOffset + k];
            switch (prev.kind) {
                case SegmentKind::FromTo:
                case SegmentKind::To:
                case SegmentKind::QuadraticBezier:
                case SegmentKind::CubicBezier:
                case SegmentKind::Jump:
                    cur = MergeMaskedChannels(cur, prev.toValue, prev.binding.channelMask);
                    break;
                case SegmentKind::By:
                    for (uint8_t ch = 0; ch < 4; ++ch) {
                        if (((prev.binding.channelMask >> ch) & 1u) != 0u) {
                            cur.c[ch] += prev.deltaValue.c[ch];
                        }
                    }
                    break;
                case SegmentKind::Punch:
                case SegmentKind::Shake:
                    // Endpoint-attenuated offsets return to base at end of segment.
                    break;
            }
        }
        return cur;
    };

    // Binary search for rightmost segment with startNs <= localTimeNs.
    const LiveSegment& firstSeg = m_segments[track.segmentOffset];
    if (localTimeNs < firstSeg.startNs) {
        // Before first segment: hold root captured value (or zero for additive).
        return root.conflictPolicy == ConflictPolicy::Additive ? PropertyValue{} : track.capturedBase;
    }

    uint32_t lo = 0;
    uint32_t hi = track.segmentCount;
    while (lo + 1u < hi) {
        const uint32_t mid = lo + ((hi - lo) >> 1u);
        if (m_segments[track.segmentOffset + mid].startNs <= localTimeNs) {
            lo = mid;
        } else {
            hi = mid;
        }
    }

    const LiveSegment& activeSeg = m_segments[track.segmentOffset + lo];
    const PropertyValue segBase = resolveSegmentBase(lo);

    // If in a gap after activeSeg.endNs, hold activeSeg's end value.
    const TimeNs clampedLocal = localTimeNs > activeSeg.endNs ? activeSeg.endNs : localTimeNs;
    PropertyValue evaluated =
        EvaluateSegmentValue(activeSeg, segBase, lapIndex, clampedLocal, swapYoyo, incremental, reversedOddLap);
    if (root.conflictPolicy != ConflictPolicy::Additive) {
        ApplyClampsIfNeeded(track.binding, evaluated);
    }
    return evaluated;
}

bool TweenEngine::CountCrossingEvents(const RootRow& root, TimeNs oldCursorNs, TimeNs newCursorNs, bool activating,
                                      bool completing, uint32_t& outCount) const noexcept {
    outCount = 0;
    uint64_t total = 0;

    if (activating && root.onStartTag != 0) {
        ++total;
    }
    if (activating && !root.completeRequested && root.eventCount > 0) {
        for (uint32_t e = 0; e < root.eventCount; ++e) {
            const LiveEvent& ev = m_events[root.eventOffset + e];
            if (ev.callbackTag != 0 && ev.timeNs == 0) {
                ++total;
            }
        }
    }
    if (completing && root.onCompleteTag != 0) {
        ++total;
    }

    // Zero-duration or Forced Complete skips intermediate markers per tween.md §4.
    if (root.zeroDuration || root.completeRequested || root.eventCount == 0 || oldCursorNs == newCursorNs) {
        if (total > UINT32_MAX) {
            return false;
        }
        outCount = static_cast<uint32_t>(total);
        return true;
    }

    const TimeNs D = root.singleDurationNs;
    if (D <= 0) {
        outCount = static_cast<uint32_t>(total);
        return true;
    }

    const bool forward = (newCursorNs > oldCursorNs);
    const TimeNs loT = forward ? oldCursorNs : newCursorNs;
    const TimeNs hiT = forward ? newCursorNs : oldCursorNs;

    // Interval is (loT, hiT] when forward, [loT, hiT) when reverse.
    const uint64_t firstLap = static_cast<uint64_t>(loT) / static_cast<uint64_t>(D);
    uint64_t lastLap = static_cast<uint64_t>(hiT) / static_cast<uint64_t>(D);
    if (root.repeatCount > 0u && lastLap >= root.repeatCount) {
        lastLap = root.repeatCount - 1u;
    }

    auto countInSingleLap = [&](uint64_t lap) noexcept -> uint64_t {
        const bool rewindOdd = (root.loopMode == LoopMode::Rewind) && ((lap & 1u) != 0u);
        const bool isFinalLap = (root.repeatCount > 0u) && (lap + 1u == root.repeatCount);
        const TimeNs lapBase = static_cast<TimeNs>(lap) * D;
        uint64_t lapCount = 0;
        for (uint32_t e = 0; e < root.eventCount; ++e) {
            const LiveEvent& ev = m_events[root.eventOffset + e];
            if (ev.callbackTag == 0) {
                continue;
            }
            // In Rewind mode, turnaround point belongs only to arriving lap (skip starting turnaround).
            if (root.loopMode == LoopMode::Rewind && lap > 0) {
                if (rewindOdd && ev.timeNs == D) {
                    continue;
                }
                if (!rewindOdd && ev.timeNs == 0) {
                    continue;
                }
            }
            // Do not fire next-lap start on final lap boundary (already prevented by lap < repeatCount).
            (void)isFinalLap;
            const TimeNs unfolded = rewindOdd ? (lapBase + (D - ev.timeNs)) : (lapBase + ev.timeNs);
            const bool inside = forward ? (unfolded > oldCursorNs && unfolded <= newCursorNs)
                                        : (unfolded >= newCursorNs && unfolded < oldCursorNs);
            if (inside) {
                ++lapCount;
            }
        }
        return lapCount;
    };

    if (lastLap <= firstLap + 1u) {
        for (uint64_t lap = firstLap; lap <= lastLap; ++lap) {
            total += countInSingleLap(lap);
        }
    } else {
        // First partial lap + last partial lap + O(1) checked multiplication for full middle laps!
        total += countInSingleLap(firstLap);
        total += countInSingleLap(lastLap);
        const uint64_t middleLaps = lastLap - firstLap - 1u;

        // Count events in one full even lap and one full odd lap.
        uint64_t evenFull = 0;
        uint64_t oddFull = 0;
        for (uint32_t e = 0; e < root.eventCount; ++e) {
            const LiveEvent& ev = m_events[root.eventOffset + e];
            if (ev.callbackTag == 0) {
                continue;
            }
            if (root.loopMode == LoopMode::Rewind) {
                if (ev.timeNs != 0) {
                    ++evenFull;
                }
                if (ev.timeNs != D) {
                    ++oddFull;
                }
            } else {
                ++evenFull;
                ++oddFull;
            }
        }
        const uint64_t firstMid = firstLap + 1u;
        const uint64_t oddCount = ((firstMid & 1u) != 0u) ? ((middleLaps + 1u) / 2u) : (middleLaps / 2u);
        const uint64_t evenCount = middleLaps - oddCount;

        int64_t evenProd = 0;
        int64_t oddProd = 0;
        if (evenCount > static_cast<uint64_t>(INT64_MAX) || oddCount > static_cast<uint64_t>(INT64_MAX) ||
            !CheckedMul(static_cast<int64_t>(evenCount), static_cast<int64_t>(evenFull), evenProd) ||
            !CheckedMul(static_cast<int64_t>(oddCount), static_cast<int64_t>(oddFull), oddProd)) {
            return false; // Overflow!
        }
        int64_t midTotal = 0;
        if (!CheckedAdd(evenProd, oddProd, midTotal) || midTotal < 0) {
            return false;
        }
        if (total > UINT64_MAX - static_cast<uint64_t>(midTotal)) {
            return false;
        }
        total += static_cast<uint64_t>(midTotal);
    }

    if (total > UINT32_MAX) {
        return false;
    }
    outCount = static_cast<uint32_t>(total);
    return true;
}

void TweenEngine::EmitCrossingEvents(const RootRow& root, const StepClock& clock, TimeNs oldCursorNs,
                                     TimeNs newCursorNs, TimeNs effectiveDtNs, bool activating, bool completing,
                                     uint32_t writeOffset, uint32_t expectedCount) noexcept {
    uint32_t cursor = writeOffset;
    uint32_t localSeq = 0;
    const TweenHandle handle{m_config.sessionId, m_config.worldKey, root.slot, root.generation, root.playGeneration, 0};

    auto pushEv = [&](uint64_t tag, NotificationKind kind, uint32_t lapIdx, uint32_t segIdx, uint64_t fracNum,
                      uint64_t fracDen) noexcept {
        if (cursor >= writeOffset + expectedCount) {
            return;
        }
        NotificationEvent ev{};
        ev.handle = handle;
        ev.target = root.ownerTarget;
        ev.scopeId = root.scopeId;
        ev.updateSequence = clock.updateSequence;
        ev.callbackTag = tag;
        ev.createOrder = root.createOrder;
        ev.crossFractionNum = fracNum;
        ev.crossFractionDen = fracDen > 0 ? fracDen : 1u;
        ev.lapIndex = lapIdx;
        ev.segmentIndex = segIdx;
        ev.localEventIndex = localSeq++;
        ev.domain = root.domain;
        ev.kind = kind;
        ev.direction = root.direction;
        m_stagedNotifications[cursor++] = ev;
    };

    if (activating && root.onStartTag != 0) {
        pushEv(root.onStartTag, NotificationKind::OnStart, 0u, kInvalidIndex, 0u, 1u);
    }
    if (activating && !root.completeRequested && root.eventCount > 0) {
        for (uint32_t e = 0; e < root.eventCount; ++e) {
            const LiveEvent& ev = m_events[root.eventOffset + e];
            if (ev.callbackTag != 0 && ev.timeNs == 0) {
                pushEv(ev.callbackTag, ev.kind, 0u, ev.segmentIndex, 0u, 1u);
            }
        }
    }

    const bool forward = (newCursorNs > oldCursorNs);
    const uint64_t den = effectiveDtNs > 0 ? static_cast<uint64_t>(effectiveDtNs) : 1u;

    if (!root.zeroDuration && !root.completeRequested && root.eventCount > 0 && oldCursorNs != newCursorNs &&
        root.singleDurationNs > 0) {
        const TimeNs D = root.singleDurationNs;
        const TimeNs loT = forward ? oldCursorNs : newCursorNs;
        const TimeNs hiT = forward ? newCursorNs : oldCursorNs;
        const uint64_t firstLap = static_cast<uint64_t>(loT) / static_cast<uint64_t>(D);
        uint64_t lastLap = static_cast<uint64_t>(hiT) / static_cast<uint64_t>(D);
        if (root.repeatCount > 0u && lastLap >= root.repeatCount) {
            lastLap = root.repeatCount - 1u;
        }

        if (forward) {
            for (uint64_t lap = firstLap; lap <= lastLap; ++lap) {
                const bool rewindOdd = (root.loopMode == LoopMode::Rewind) && ((lap & 1u) != 0u);
                const TimeNs lapBase = static_cast<TimeNs>(lap) * D;
                if (!rewindOdd) {
                    for (uint32_t e = 0; e < root.eventCount; ++e) {
                        const LiveEvent& ev = m_events[root.eventOffset + e];
                        if (ev.callbackTag == 0) {
                            continue;
                        }
                        if (root.loopMode == LoopMode::Rewind && lap > 0 && ev.timeNs == 0) {
                            continue;
                        }
                        const TimeNs unfolded = lapBase + ev.timeNs;
                        if (unfolded > oldCursorNs && unfolded <= newCursorNs) {
                            const uint64_t num = static_cast<uint64_t>(unfolded - oldCursorNs);
                            pushEv(ev.callbackTag, ev.kind, static_cast<uint32_t>(lap), ev.segmentIndex, num, den);
                        }
                    }
                } else {
                    for (uint32_t rev = root.eventCount; rev > 0; --rev) {
                        const LiveEvent& ev = m_events[root.eventOffset + (rev - 1u)];
                        if (ev.callbackTag == 0 || ev.timeNs == D) {
                            continue;
                        }
                        const TimeNs unfolded = lapBase + (D - ev.timeNs);
                        if (unfolded > oldCursorNs && unfolded <= newCursorNs) {
                            const uint64_t num = static_cast<uint64_t>(unfolded - oldCursorNs);
                            pushEv(ev.callbackTag, ev.kind, static_cast<uint32_t>(lap), ev.segmentIndex, num, den);
                        }
                    }
                }
            }
        } else {
            // Reverse traversal: visit laps from lastLap down to firstLap.
            for (uint64_t lap = lastLap + 1u; lap > firstLap; --lap) {
                const uint64_t k = lap - 1u;
                const bool rewindOdd = (root.loopMode == LoopMode::Rewind) && ((k & 1u) != 0u);
                const TimeNs lapBase = static_cast<TimeNs>(k) * D;
                if (!rewindOdd) {
                    for (uint32_t rev = root.eventCount; rev > 0; --rev) {
                        const LiveEvent& ev = m_events[root.eventOffset + (rev - 1u)];
                        if (ev.callbackTag == 0) {
                            continue;
                        }
                        if (root.loopMode == LoopMode::Rewind && k > 0 && ev.timeNs == 0) {
                            continue;
                        }
                        const TimeNs unfolded = lapBase + ev.timeNs;
                        if (unfolded >= newCursorNs && unfolded < oldCursorNs) {
                            const uint64_t num = static_cast<uint64_t>(oldCursorNs - unfolded);
                            pushEv(ev.callbackTag, ev.kind, static_cast<uint32_t>(k), ev.segmentIndex, num, den);
                        }
                    }
                } else {
                    for (uint32_t e = 0; e < root.eventCount; ++e) {
                        const LiveEvent& ev = m_events[root.eventOffset + e];
                        if (ev.callbackTag == 0 || ev.timeNs == D) {
                            continue;
                        }
                        const TimeNs unfolded = lapBase + (D - ev.timeNs);
                        if (unfolded >= newCursorNs && unfolded < oldCursorNs) {
                            const uint64_t num = static_cast<uint64_t>(oldCursorNs - unfolded);
                            pushEv(ev.callbackTag, ev.kind, static_cast<uint32_t>(k), ev.segmentIndex, num, den);
                        }
                    }
                }
            }
        }
    }

    if (completing && root.onCompleteTag != 0) {
        const uint32_t finalLap = root.repeatCount > 0u ? (root.repeatCount - 1u) : 0u;
        uint64_t fracNum = 0;
        if (!root.zeroDuration && !root.completeRequested && effectiveDtNs > 0) {
            const TimeNs dist = forward ? (newCursorNs - oldCursorNs) : (oldCursorNs - newCursorNs);
            fracNum = dist > 0 ? static_cast<uint64_t>(dist) : 0u;
        }
        pushEv(root.onCompleteTag, NotificationKind::OnComplete, finalLap, kInvalidIndex, fracNum, den);
    }
}

void TweenEngine::SortPublishedNotifications(uint32_t count) noexcept {
    if (count > 1u) {
        StableSortNotifications(Span<NotificationEvent>(m_stagedNotifications.Data(), count));
    }
}

StepReport TweenEngine::Step(const StepClock& clock, IPropertyBridge& bridge, INotificationSink* sink) noexcept {
    StepReport report{};
    if (!m_initialized) {
        report.error = MakeTweenError(ErrorCode::InvalidState, StringView("TweenEngine not initialized"));
        return report;
    }
    if (m_inDispatch) {
        // Recursive Step() from inside a callback is strictly forbidden (time-events.md §4.2).
        report.error = MakeTweenError(ErrorCode::InvalidState, StringView("recursive Step during notification dispatch"));
        return report;
    }
    if (clock.sessionId != m_config.sessionId || clock.worldKey != m_config.worldKey) {
        report.error = MakeTweenError(ErrorCode::CrossContext, StringView("StepClock world/session mismatch"));
        return report;
    }
    if (clock.visualDtNs < 0 || clock.uiUnscaledDtNs < 0) {
        report.error = MakeTweenError(ErrorCode::InvalidArgument, StringView("negative dt in StepClock"));
        return report;
    }
    // Redraw / multi-viewport guard: redraw-only or same updateSequence MUST NOT re-advance or re-emit!
    if (clock.isRedrawOnly || (m_hasConsumedAnySequence && clock.updateSequence == m_lastConsumedUpdateSequence)) {
        report.skippedDuplicateSequence = true;
        return report;
    }

    // Phase 1: Commit queued submit/control commands from front queue.
    CommitQueuedCommands(clock, bridge);

    // Phase 2: Preflight ALL live roots without mutating ANY root phase, property, or notification state.
    m_candidates.Clear();
    m_retireList.Clear();

    uint64_t totalNotificationsNeeded = 0;
    uint64_t totalWritesNeeded = 0;

    for (uint32_t i = 0; i < m_roots.Size(); ++i) {
        const RootRow& root = m_roots[i];
        const TweenHandle rootHandle{m_config.sessionId, m_config.worldKey, root.slot, root.generation,
                                     root.playGeneration, 0};

        CandidatePhase cand{};
        cand.denseIndex = i;
        cand.nextCursorNs = root.totalCursorNs;
        cand.nextSpeedRemainder = root.speedRemainder;
        cand.nextState = root.state;

        // Check if target lease was invalidated or became stale in bridge.
        bool leaseStale = IsTargetInvalidated(root.ownerTarget);
        if (!leaseStale) {
            for (uint32_t t = 0; t < root.trackCount; ++t) {
                const PropertyBindingKey& b = m_tracks[root.trackOffset + t].binding;
                if (IsTargetInvalidated(b.target) || bridge.ValidateTarget(b) != ErrorCode::Ok) {
                    leaseStale = true;
                    break;
                }
            }
        }
        if (leaseStale) {
            cand.willRetire = true;
            cand.nextState = TweenState::Canceled;
            (void)m_candidates.TryPushBack(cand);
            continue;
        }

        if (root.completeRequested) {
            cand.nextCursorNs = (root.direction == PlaybackDirection::Forward) ? root.totalDurationNs : 0;
            cand.nextSpeedRemainder = 0;
            cand.nextState = TweenState::Completed;
            cand.willActivate = !root.activated;
            cand.willComplete = true;
            cand.willRetire = true;
            cand.didAdvance = true;
            cand.writeCount = root.trackCount;
        } else if (!root.activated) {
            // New root activates at start phase with 0 dt; zero-duration single completes immediately.
            cand.willActivate = true;
            cand.didAdvance = true;
            cand.writeCount = root.trackCount;
            if (root.zeroDuration) {
                cand.willComplete = true;
                cand.willRetire = true;
                cand.nextState = TweenState::Completed;
            }
        } else if (root.justResetThisStep) {
            // Seek / Restart publishes requested phase with 0 dt and zero callback emission (except Restart OnStart).
            cand.didAdvance = true;
            cand.writeCount = root.trackCount;
        } else if (root.state == TweenState::Active) {
            TimeNs rawDtNs = 0;
            if (root.domain == TimeDomain::WorldVisual) {
                rawDtNs = clock.worldPaused ? 0 : clock.visualDtNs;
            } else {
                rawDtNs = clock.uiPaused ? 0 : clock.uiUnscaledDtNs;
            }

            if (rawDtNs > 0 && root.speedFixed > 0) {
                uint64_t scaledDtU64 = 0;
                uint64_t nextRem = 0;
                if (!CheckedMulAddDivU64(static_cast<uint64_t>(rawDtNs), root.speedFixed, root.speedRemainder,
                                         kSpeedScale, scaledDtU64, nextRem) ||
                    scaledDtU64 > static_cast<uint64_t>(INT64_MAX)) {
                    report.error = MakeTweenError(ErrorCode::Overflow, StringView("scaled delta time overflow"));
                    report.firstFailedRoot = rootHandle;
                    return report;
                }
                const TimeNs scaledDtNs = static_cast<TimeNs>(scaledDtU64);
                cand.nextSpeedRemainder = nextRem;
                cand.effectiveDtNs = scaledDtNs;

                if (scaledDtNs > 0) {
                    cand.didAdvance = true;
                    cand.writeCount = root.trackCount;
                    if (root.direction == PlaybackDirection::Forward) {
                        TimeNs nextCursor = 0;
                        if (!CheckedAdd(root.totalCursorNs, scaledDtNs, nextCursor)) {
                            report.error = MakeTweenError(ErrorCode::Overflow, StringView("forward cursor overflow"));
                            report.firstFailedRoot = rootHandle;
                            return report;
                        }
                        if (root.repeatCount > 0u && nextCursor >= root.totalDurationNs) {
                            cand.nextCursorNs = root.totalDurationNs;
                            cand.willComplete = true;
                            cand.willRetire = true;
                            cand.nextState = TweenState::Completed;
                        } else {
                            cand.nextCursorNs = nextCursor;
                        }
                    } else {
                        if (scaledDtNs >= root.totalCursorNs) {
                            cand.nextCursorNs = 0;
                            cand.willComplete = true;
                            cand.willRetire = true;
                            cand.nextState = TweenState::Completed;
                        } else {
                            cand.nextCursorNs = root.totalCursorNs - scaledDtNs;
                        }
                    }
                }
            }
        }

        // Preflight crossing event count (O(1) for zero-event multi-lap jumps; overflow-checked).
        uint32_t evCount = 0;
        if (cand.didAdvance) {
            if (!CountCrossingEvents(root, root.totalCursorNs, cand.nextCursorNs, cand.willActivate, cand.willComplete,
                                     evCount)) {
                report.error = MakeTweenError(ErrorCode::Overflow, StringView("notification count overflow"));
                report.firstFailedRoot = rootHandle;
                return report;
            }
        }

        cand.eventOffset = static_cast<uint32_t>(totalNotificationsNeeded);
        cand.eventCount = evCount;
        totalNotificationsNeeded += evCount;

        if (totalNotificationsNeeded > m_stagedNotifications.Capacity()) {
            report.error = MakeTweenError(ErrorCode::OutOfCapacity, StringView("notification staging buffer full"));
            report.firstFailedRoot = rootHandle;
            report.requiredCapacity = totalNotificationsNeeded > UINT32_MAX
                                          ? UINT32_MAX
                                          : static_cast<uint32_t>(totalNotificationsNeeded);
            return report;
        }

        cand.writeOffset = static_cast<uint32_t>(totalWritesNeeded);
        totalWritesNeeded += cand.writeCount;
        if (totalWritesNeeded > m_stagedWrites.Capacity()) {
            report.error = MakeTweenError(ErrorCode::OutOfCapacity, StringView("write staging buffer full"));
            report.firstFailedRoot = rootHandle;
            report.requiredCapacity =
                totalWritesNeeded > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(totalWritesNeeded);
            return report;
        }

        (void)m_candidates.TryPushBack(cand);
    }

    // Phase 3: Stage values only. Keep phases and additive offsets observable
    // at their committed values until the consumer accepts every write.
    if (m_activeAdditiveCount != 0u) {
        for (auto& entry : m_additives.AsSpan()) entry.candidateOffset = entry.currentOffset;
    }
    m_stagedWrites.Clear();
    m_stagedNotifications.Clear();
    for (uint32_t n = 0; n < static_cast<uint32_t>(totalNotificationsNeeded); ++n) {
        (void)m_stagedNotifications.TryPushBack(NotificationEvent{});
    }

    uint32_t evaluatedCount = 0;
    for (size_t c = 0; c < m_candidates.Size(); ++c) {
        const CandidatePhase& cand = m_candidates[c];
        RootRow& root = m_roots[cand.denseIndex];

        if (cand.willRetire && !cand.didAdvance) {
            // Lease became stale before evaluation; retire after loop.
            (void)m_retireList.TryPushBack(TweenHandle{m_config.sessionId, m_config.worldKey, root.slot,
                                                       root.generation, root.playGeneration, 0});
            continue;
        }

        const TimeNs oldCursorNs = root.totalCursorNs;
        if (cand.eventCount > 0) {
            EmitCrossingEvents(root, clock, oldCursorNs, cand.nextCursorNs, cand.effectiveDtNs, cand.willActivate,
                               cand.willComplete, cand.eventOffset, cand.eventCount);
        }

        if (cand.didAdvance) {
            ++evaluatedCount;
            uint32_t lapIdx = 0;
            TimeNs localNs = 0;
            bool revOdd = false;
            bool swapYoyo = false;
            bool incremental = false;
            MapTotalCursorToLapAndLocal(cand.nextCursorNs, root.singleDurationNs, root.repeatCount, root.loopMode,
                                        lapIdx, localNs, revOdd, swapYoyo, incremental);

            for (uint32_t t = 0; t < root.trackCount; ++t) {
                LiveTrack& trk = m_tracks[root.trackOffset + t];
                const PropertyValue val =
                    EvaluateTrackAt(root, trk, lapIdx, localNs, revOdd, swapYoyo, incremental);

                if (root.conflictPolicy == ConflictPolicy::Additive) {
                    // Update additive contribution entry for this root/track.
                    for (size_t a = 0; a < m_additives.Size(); ++a) {
                        if (m_additives[a].rootSlot == root.slot && m_additives[a].rootGeneration == root.generation &&
                            SamePropertyAddress(m_additives[a].binding, trk.binding) &&
                            m_additives[a].binding.channelMask == trk.binding.channelMask) {
                            m_additives[a].candidateOffset = val;
                            break;
                        }
                    }
                    // Compute base + ordered sum of all active additive contributions in createOrder.
                    PropertyValue base{};
                    const ErrorCode readRc = bridge.ReadAbsolute(trk.binding, base);
                    if (readRc != ErrorCode::Ok) {
                        report.error = MakeTweenError(readRc, StringView("additive base read failed"));
                        return report;
                    }
                    {
                        PropertyValue combined = base;
                        // Accumulate in ascending createOrder (stable, independent of swap-remove compaction).
                        uint64_t lastOrder = 0;
                        for (size_t pass = 0; pass < m_additives.Size(); ++pass) {
                            uint64_t minOrder = UINT64_MAX;
                            size_t minIdx = m_additives.Size();
                            for (size_t a = 0; a < m_additives.Size(); ++a) {
                                if (m_additives[a].active && SamePropertyAddress(m_additives[a].binding, trk.binding) &&
                                    m_additives[a].createOrder > lastOrder && m_additives[a].createOrder < minOrder) {
                                    minOrder = m_additives[a].createOrder;
                                    minIdx = a;
                                }
                            }
                            if (minIdx == m_additives.Size()) {
                                break;
                            }
                            lastOrder = minOrder;
                            const AdditiveEntry& ae = m_additives[minIdx];
                            for (uint8_t ch = 0; ch < 4; ++ch) {
                                if (((ae.binding.channelMask >> ch) & 1u) != 0u) {
                                    combined.c[ch] += ae.candidateOffset.c[ch];
                                }
                            }
                        }
                        ApplyClampsIfNeeded(trk.binding, combined);
                        PropertyWriteItem wi{};
                        wi.binding = trk.binding;
                        wi.value = combined;
                        wi.absoluteBase = base;
                        wi.rootSlot = root.slot;
                        wi.rootGeneration = root.generation;
                        wi.writesAbsolute = false;
                        (void)m_stagedWrites.TryPushBack(wi);
                    }
                } else {
                    const PropertyValue absBase = val;
                    PropertyValue finalVal = val;
                    // If any active additive contributors exist on this property, sum them in stable createOrder.
                    if (m_activeAdditiveCount > 0) {
                        uint64_t lastOrder = 0;
                        for (size_t pass = 0; pass < m_additives.Size(); ++pass) {
                            uint64_t minOrder = UINT64_MAX;
                            size_t minIdx = m_additives.Size();
                            for (size_t a = 0; a < m_additives.Size(); ++a) {
                                if (m_additives[a].active && SamePropertyAddress(m_additives[a].binding, trk.binding) &&
                                    m_additives[a].createOrder > lastOrder && m_additives[a].createOrder < minOrder) {
                                    minOrder = m_additives[a].createOrder;
                                    minIdx = a;
                                }
                            }
                            if (minIdx == m_additives.Size()) {
                                break;
                            }
                            lastOrder = minOrder;
                            const AdditiveEntry& ae = m_additives[minIdx];
                            for (uint8_t ch = 0; ch < 4; ++ch) {
                                if (((ae.binding.channelMask >> ch) & 1u) != 0u) {
                                    finalVal.c[ch] += ae.candidateOffset.c[ch];
                                }
                            }
                        }
                        ApplyClampsIfNeeded(trk.binding, finalVal);
                    }
                    PropertyWriteItem wi{};
                    wi.binding = trk.binding;
                    wi.value = finalVal;
                    wi.absoluteBase = absBase;
                    wi.rootSlot = root.slot;
                    wi.rootGeneration = root.generation;
                    wi.writesAbsolute = true;
                    (void)m_stagedWrites.TryPushBack(wi);
                }
            }
        }

        if (cand.willRetire) {
            (void)m_retireList.TryPushBack(TweenHandle{m_config.sessionId, m_config.worldKey, root.slot,
                                                       root.generation, root.playGeneration, 0});
        }
    }

    // Apply contiguous batch write once per step.
    if (!m_stagedWrites.IsEmpty()) {
        const ErrorCode writeRc = bridge.ApplyWrites(m_stagedWrites.AsSpan());
        if (writeRc != ErrorCode::Ok) {
            report.error = MakeTweenError(writeRc, StringView("property bridge ApplyWrites failed"));
            return report;
        }
    }

    // The bridge accepted the whole batch. Phase, offsets, notifications and
    // completion accounting must be committed together, including retry at the
    // same updateSequence after a transient bridge rejection.
    if (m_activeAdditiveCount != 0u) {
        for (auto& entry : m_additives.AsSpan()) entry.currentOffset = entry.candidateOffset;
    }
    for (const auto& cand : m_candidates.AsSpan()) {
        if (cand.willRetire && !cand.didAdvance) continue;
        RootRow& root = m_roots[cand.denseIndex];
        root.totalCursorNs = cand.nextCursorNs;
        root.speedRemainder = cand.nextSpeedRemainder;
        root.state = cand.nextState;
        if (cand.willActivate) root.activated = true;
        root.justResetThisStep = false;
        root.completeRequested = false;
        root.lastUpdateSequence = clock.updateSequence;
        if (cand.willComplete) ++m_totalCompleted;
        if (cand.willRetire) root.pendingRetire = true;
    }
    m_lastConsumedUpdateSequence = clock.updateSequence;
    m_hasConsumedAnySequence = true;

    const uint32_t emittedCount = static_cast<uint32_t>(m_stagedNotifications.Size());
    SortPublishedNotifications(emittedCount);

    // Phase 4: Delayed notification dispatch on owner thread with re-entrancy isolation.
    // Completed roots remain alive with terminal tickets until dispatch finishes, then retire.
    uint32_t delivered = 0;
    uint32_t dropped = 0;
    if (sink != nullptr && emittedCount > 0) {
        m_inDispatch = true;
        for (uint32_t n = 0; n < emittedCount; ++n) {
            const NotificationEvent& ev = m_stagedNotifications[n];
            // Re-verify handle, playGeneration, and target lease right before delivering!
            uint32_t dense = 0;
            bool valid = (ResolveHandleChecked(ev.handle, dense) == ErrorCode::Ok);
            if (valid && ev.target.IsValid()) {
                if (IsTargetInvalidated(ev.target)) {
                    valid = false;
                } else {
                    const RootRow& r = m_roots[dense];
                    for (uint32_t t = 0; t < r.trackCount; ++t) {
                        const PropertyBindingKey& b = m_tracks[r.trackOffset + t].binding;
                        if (IsTargetInvalidated(b.target) || bridge.ValidateTarget(b) != ErrorCode::Ok) {
                            valid = false;
                            break;
                        }
                    }
                }
            }
            if (!valid) {
                ++dropped;
                ++m_totalDroppedNotifications;
                continue;
            }
            const ErrorCode cbRc = sink->OnTweenNotification(ev);
            if (cbRc != ErrorCode::Ok) {
                if (report.firstCallbackError.IsOk()) {
                    report.firstCallbackError = MakeTweenError(cbRc, StringView("notification callback failed"), n);
                    report.deliveredBeforeCallbackError = delivered;
                }
            } else {
                ++delivered;
            }
        }
        m_inDispatch = false;
    }

    // Phase 5: Retire completed/stale roots at structural commit point (re-resolving each handle).
    uint32_t retired = 0;
    for (size_t r = 0; r < m_retireList.Size(); ++r) {
        const TweenHandle h = m_retireList[r];
        uint32_t dense = 0;
        if (ResolveHandleChecked(h, dense) == ErrorCode::Ok) {
            RetireRootImmediate(h.slot, h.generation, &bridge);
            ++retired;
        }
    }

    // Swap front/back command queues so re-entrant commands from callbacks execute on the NEXT Step().
    m_frontQueueIndex = static_cast<uint8_t>(m_frontQueueIndex ^ 1u);

    report.evaluatedRoots = evaluatedCount;
    report.writtenProperties = static_cast<uint32_t>(m_stagedWrites.Size());
    report.emittedNotifications = emittedCount;
    report.deliveredNotifications = delivered;
    report.droppedNotifications = dropped;
    report.retiredRoots = retired;
    return report;
}

Result<void> TweenEngine::ResizeNotificationCapacity(uint32_t newMaxNotifications) noexcept {
    if (!m_initialized || m_inDispatch || newMaxNotifications == 0) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot resize notification buffer right now"));
    }
    if (!m_stagedNotifications.Reserve(newMaxNotifications)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve notification buffer"));
    }
    m_config.maxNotificationsPerStep = newMaxNotifications;
    return Result<void>::Success();
}

Result<void> TweenEngine::ResizeWriteCapacity(uint32_t newMaxWrites) noexcept {
    if (!m_initialized || m_inDispatch || newMaxWrites == 0) {
        return MakeTweenError(ErrorCode::InvalidState, StringView("cannot resize write buffer right now"));
    }
    if (!m_stagedWrites.Reserve(newMaxWrites)) {
        return MakeTweenError(ErrorCode::OutOfMemory, StringView("failed to reserve write buffer"));
    }
    m_config.maxWritesPerStep = newMaxWrites;
    return Result<void>::Success();
}

TweenPoolStats TweenEngine::Stats() const noexcept {
    TweenPoolStats s{};
    s.liveRoots = static_cast<uint32_t>(m_roots.Size());
    s.maxRoots = m_config.maxRoots;
    s.exhaustedSlots = m_exhaustedSlotCount;
    s.liveSegments = m_liveSegmentCount;
    s.maxSegments = static_cast<uint32_t>(m_segments.Size());
    s.liveBindings = m_liveTrackCount;
    s.maxBindings = static_cast<uint32_t>(m_tracks.Size());
    s.activeAdditiveEntries = m_activeAdditiveCount;
    s.pendingCommands = static_cast<uint32_t>(m_commandQueues[0].commands.Size() + m_commandQueues[1].commands.Size());
    s.totalSubmitted = m_totalSubmitted;
    s.totalRejected = m_totalRejected;
    s.totalCompleted = m_totalCompleted;
    s.totalDroppedNotifications = m_totalDroppedNotifications;
    return s;
}

} // namespace nova::tween
