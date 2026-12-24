#pragma once

#include <stdint.h>
#include <stddef.h>

#include "tween_types.hpp"
#include "tween_easing.hpp"
#include "tween_plan.hpp"
#include "tween_sequence.hpp"

namespace nova::tween {

struct SubmitOptions {
    ConflictPolicy conflictPolicy = ConflictPolicy::Reject;
    uint64_t scopeId = 0;
    TargetKey ownerTarget{}; // Optional owning target lease; if unset, uses first segment's target
    double speed = 1.0;
    uint64_t onStartTag = 0;
    uint64_t onCompleteTag = 0;
    uint64_t requestDedupeKey = 0; // Optional idempotent retry key (0 = no dedup)
};

// Native STL-free Tween engine (P10).
// - Dense SoA root pool with generation-checked value handles and permanent retirement on exhaustion.
// - Per-channel property occupancy & atomic Replace conflict resolution + order-stable Additive offsets.
// - Dual-buffered command queue for safe callback re-entrancy (commands issued inside callbacks apply next turn).
// - Atomic preflighted Step() with zero steady-state allocations once initialized.
class TweenEngine {
public:
    TweenEngine() noexcept = default;
    ~TweenEngine() noexcept;

    TweenEngine(const TweenEngine&) = delete;
    TweenEngine& operator=(const TweenEngine&) = delete;
    TweenEngine(TweenEngine&&) = delete;
    TweenEngine& operator=(TweenEngine&&) = delete;

    // Pre-allocates all pools and staging buffers up front; steady-state stepping performs 0 allocations.
    [[nodiscard]] Result<void> Initialize(const TweenEngineConfig& config, AllocatorContext allocator) noexcept;
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }

    // Registers or updates a versioned custom easing curve table.
    [[nodiscard]] Result<CustomCurveRef> RegisterCustomCurve(const CustomCurveTable& table) noexcept;

    // ---- Queued submission & resolution (applied at CommitCommands / Step) ----
    // Submits a sealed plan (copied into pre-allocated pool storage at commit time).
    // Safe to call re-entrantly during notification dispatch (lands in back queue for next turn).
    [[nodiscard]] Result<RequestTicket> Submit(const TweenPlan& plan, const SubmitOptions& options) noexcept;
    [[nodiscard]] Result<RequestTicket> SubmitSequence(const TweenSequencePlan& sequence,
                                                       const SubmitOptions& options) noexcept;
    [[nodiscard]] Result<RequestTicket> SubmitGroup(const TweenGroup& group, const SubmitOptions& options) noexcept;
    [[nodiscard]] ResolveResult Resolve(RequestTicket ticket) const noexcept;
    // Resolve commands at a fixed-step commit boundary without consuming visual time.
    [[nodiscard]] Result<void> CommitPending(IPropertyBridge& bridge) noexcept;

    // Queued control operations (checked by session, worldKey, slot, generation, and playGeneration).
    [[nodiscard]] Result<void> Pause(TweenHandle handle) noexcept;
    [[nodiscard]] Result<void> Resume(TweenHandle handle) noexcept;
    [[nodiscard]] Result<void> SetSpeed(TweenHandle handle, double speed) noexcept;
    [[nodiscard]] Result<void> SetPlaybackRate(TweenHandle handle, double playbackRate) noexcept;
    [[nodiscard]] Result<void> Reverse(TweenHandle handle) noexcept;
    [[nodiscard]] Result<void> Seek(TweenHandle handle, TimeNs totalTimeNs) noexcept;
    [[nodiscard]] Result<TweenHandle> Restart(TweenHandle handle) noexcept;
    [[nodiscard]] Result<void> Stop(TweenHandle handle) noexcept;
    [[nodiscard]] Result<void> Complete(TweenHandle handle) noexcept;
    [[nodiscard]] Result<void> Cancel(TweenHandle handle) noexcept;

    // Scope & target revocation (immediate lease invalidation; does not rely on lossy async cancel).
    [[nodiscard]] Result<uint32_t> StopScope(uint64_t scopeId) noexcept;
    [[nodiscard]] Result<uint32_t> CancelScope(uint64_t scopeId) noexcept;
    // Immediately invalidates a destroyed/recycled target lease: revokes associated roots,
    // drops any pending/in-flight notifications, and removes additive contributions.
    void InvalidateTarget(TargetKey target) noexcept;
    void InvalidateScope(uint64_t scopeId) noexcept;

    // Clears retained property override on channels with no active writer.
    [[nodiscard]] Result<void> Clear(const PropertyBindingKey& binding, IPropertyBridge& bridge) noexcept;

    // ---- Inspection (reads committed state only; never partially fills undersized buffers) ----
    [[nodiscard]] Result<TweenInspectInfo> Inspect(TweenHandle handle) const noexcept;
    [[nodiscard]] bool IsAlive(TweenHandle handle) const noexcept;
    // Writes active handles matching target into outBuffer. If outBuffer is too small,
    // returns BufferTooSmall with required count in outRequiredCount and writes 0 items.
    [[nodiscard]] Result<uint32_t> ListByTarget(TargetKey target, Span<TweenHandle> outBuffer,
                                                uint32_t& outRequiredCount) const noexcept;
    [[nodiscard]] Result<uint32_t> ListByScope(uint64_t scopeId, Span<TweenHandle> outBuffer,
                                               uint32_t& outRequiredCount) const noexcept;

    // ---- Execution ----
    // Commits queued submit/control commands and steps all active roots atomically for clock.updateSequence.
    // Re-entering Step() from inside INotificationSink returns ErrorCode::InvalidState.
    // Re-calling Step() with an already-consumed updateSequence returns ok with skippedDuplicateSequence = true.
    [[nodiscard]] StepReport Step(const StepClock& clock, IPropertyBridge& bridge,
                                  INotificationSink* sink) noexcept;

    // Explicit capacity adjustment outside hot loop (e.g. after OutOfCapacity recovery before retry).
    [[nodiscard]] Result<void> ResizeNotificationCapacity(uint32_t newMaxNotifications) noexcept;
    [[nodiscard]] Result<void> ResizeWriteCapacity(uint32_t newMaxWrites) noexcept;

    [[nodiscard]] TweenPoolStats Stats() const noexcept;
    [[nodiscard]] const TweenEngineConfig& Config() const noexcept { return m_config; }

private:
    struct SlotEntry {
        uint32_t generation = 1;
        uint32_t denseOrNextFree = kInvalidIndex;
        bool occupied = false;
        bool exhausted = false;
    };

    // Dense hot root row (SoA-grouped hot state).
    struct RootRow {
        uint32_t slot = kInvalidIndex;
        uint32_t generation = 0;
        uint32_t playGeneration = 0;
        uint64_t createOrder = 0;
        uint64_t scopeId = 0;
        TargetKey ownerTarget{};
        TimeDomain domain = TimeDomain::WorldVisual;
        LoopMode loopMode = LoopMode::Once;
        ConflictPolicy conflictPolicy = ConflictPolicy::Reject;
        TweenState state = TweenState::Active;
        PlaybackDirection direction = PlaybackDirection::Forward;
        bool activated = false;
        bool justResetThisStep = false;
        bool completeRequested = false;
        bool pendingRetire = false;
        bool zeroDuration = false;
        uint32_t repeatCount = 1; // 0 == infinite
        TimeNs totalCursorNs = 0;
        TimeNs singleDurationNs = 0;
        TimeNs totalDurationNs = 0;
        uint64_t speedFixed = kSpeedScale;
        uint64_t speedRemainder = 0;
        uint64_t lastUpdateSequence = 0;
        uint64_t onStartTag = 0;
        uint64_t onCompleteTag = 0;

        // Slices inside engine-owned flat pools (moved by handle/index, never moving segments on swap-remove).
        uint32_t segmentOffset = 0;
        uint32_t segmentCount = 0;
        uint32_t trackOffset = 0;
        uint32_t trackCount = 0;
        uint32_t eventOffset = 0;
        uint32_t eventCount = 0;
    };

    struct LiveSegment {
        PropertyBindingKey binding{};
        SegmentKind kind = SegmentKind::FromTo;
        PropertyValue fromValue{};
        PropertyValue toValue{};
        PropertyValue deltaValue{};
        Vec2 control1{};
        Vec2 control2{};
        float jumpHeight = 0.0f;
        float punchFrequency = 10.0f;
        uint32_t shakeVibrato = 10;
        uint64_t shakeSeed = 1;
        TimeNs startNs = 0;
        TimeNs endNs = 0;
        EaseType ease = EaseType::Linear;
        CustomCurveRef customCurve{};
        CubicBezierEaseParams cubicBezierEase{};
        uint32_t declarationOrder = 0;
        uint32_t prevOnTrackOffset = kInvalidIndex;
        bool startsFromCaptured = false;
        bool reverseTime = false;
        bool inUse = false;
    };

    struct LiveTrack {
        PropertyBindingKey binding{};
        PropertyValue capturedBase{};
        uint32_t rootSlot = kInvalidIndex;
        uint32_t rootGeneration = 0;
        uint32_t segmentOffset = 0;
        uint32_t segmentCount = 0;
        uint32_t segmentCursor = 0;
        bool inUse = false;
    };

    struct LiveEvent {
        TimeNs timeNs = 0;
        uint64_t callbackTag = 0;
        uint32_t declarationOrder = 0;
        uint32_t segmentIndex = kInvalidIndex;
        NotificationKind kind = NotificationKind::OnMarker;
        bool inUse = false;
    };

    struct ChannelKey {
        uint64_t entityHandleRaw = 0;
        uint64_t componentStableKey = 0;
        uint32_t fieldId = 0;
        uint8_t channelBit = 0;
        uint8_t pad[3]{};

        [[nodiscard]] constexpr bool operator==(const ChannelKey&) const noexcept = default;
    };

    struct OccupancyOwner {
        uint32_t rootSlot = kInvalidIndex;
        uint32_t rootGeneration = 0;
    };

    friend inline uint64_t HashKey(const ChannelKey& k) noexcept {
        uint64_t h = Mix64(k.entityHandleRaw ^ UINT64_C(0x9E3779B97F4A7C15));
        h = Mix64(h ^ k.componentStableKey);
        h = Mix64(h ^ ((static_cast<uint64_t>(k.fieldId) << 8u) | static_cast<uint64_t>(k.channelBit)));
        return h;
    }

    struct AdditiveEntry {
        PropertyBindingKey binding{};
        uint32_t rootSlot = kInvalidIndex;
        uint32_t rootGeneration = 0;
        uint64_t createOrder = 0;
        PropertyValue currentOffset{};
        PropertyValue candidateOffset{};
        bool active = false;
    };

    struct PendingSubmitPayload {
        TimeDomain domain = TimeDomain::WorldVisual;
        LoopMode loopMode = LoopMode::Once;
        uint32_t repeatCount = 1;
        TimeNs singleDurationNs = 0;
        TimeNs totalDurationNs = 0;
        SubmitOptions options{};
        uint64_t requestId = 0;
        uint32_t segmentStart = 0;
        uint32_t segmentCount = 0;
        uint32_t trackStart = 0;
        uint32_t trackCount = 0;
        uint32_t eventStart = 0;
        uint32_t eventCount = 0;
    };

    enum class CommandKind : uint8_t {
        Submit = 0,
        Pause,
        Resume,
        SetSpeed,
        Reverse,
        Seek,
        Restart,
        Stop,
        Complete,
        Cancel,
        StopScope,
        CancelScope,
    };

    struct QueuedCommand {
        CommandKind kind = CommandKind::Submit;
        TweenHandle handle{};
        uint64_t scopeId = 0;
        uint64_t speedFixed = kSpeedScale;
        TimeNs seekTimeNs = 0;
        uint32_t submitPayloadIndex = kInvalidIndex;
    };

    struct CommandQueueBuffer {
        Array<QueuedCommand> commands;
        Array<PendingSubmitPayload> payloads;
        Array<CompiledSegment> stagedSegments;
        Array<CompiledTrack> stagedTracks;
        Array<CompiledEvent> stagedEvents;

        CommandQueueBuffer() noexcept = default;
        explicit CommandQueueBuffer(AllocatorContext alloc) noexcept
            : commands(alloc), payloads(alloc), stagedSegments(alloc), stagedTracks(alloc), stagedEvents(alloc) {}

        void Clear() noexcept {
            commands.Clear();
            payloads.Clear();
            stagedSegments.Clear();
            stagedTracks.Clear();
            stagedEvents.Clear();
        }
    };

    struct ReceiptEntry {
        uint64_t requestId = 0;
        uint64_t dedupeKey = 0;
        ResolveStatus status = ResolveStatus::NotFound;
        TweenHandle handle{};
        Error error{};
    };

    struct CandidatePhase {
        uint32_t denseIndex = kInvalidIndex;
        TimeNs nextCursorNs = 0;
        uint64_t nextSpeedRemainder = 0;
        TweenState nextState = TweenState::Active;
        bool willActivate = false;
        bool willComplete = false;
        bool willRetire = false;
        bool didAdvance = false;
        uint32_t eventCount = 0;
        uint32_t eventOffset = 0;
        uint32_t writeCount = 0;
        uint32_t writeOffset = 0;
        TimeNs effectiveDtNs = 0;
    };

    struct InvalidatedTargetRecord {
        TargetKey target{};
        bool active = false;
    };

    // Internal helpers
    [[nodiscard]] ErrorCode ResolveHandleChecked(TweenHandle handle, uint32_t& outDenseIndex) const noexcept;
    [[nodiscard]] CommandQueueBuffer& ActiveEnqueueBuffer() noexcept;
    [[nodiscard]] bool IsTargetInvalidated(TargetKey target) const noexcept;
    void RecordInvalidatedTarget(TargetKey target) noexcept;

    [[nodiscard]] bool TryReserveSegmentBlock(uint32_t count, uint32_t& outOffset) noexcept;
    void ReleaseSegmentBlock(uint32_t offset, uint32_t count) noexcept;
    [[nodiscard]] bool TryReserveTrackBlock(uint32_t count, uint32_t& outOffset) noexcept;
    void ReleaseTrackBlock(uint32_t offset, uint32_t count) noexcept;
    [[nodiscard]] bool TryReserveEventBlock(uint32_t count, uint32_t& outOffset) noexcept;
    void ReleaseEventBlock(uint32_t offset, uint32_t count) noexcept;

    [[nodiscard]] uint32_t FreeSlotCount() const noexcept;
    [[nodiscard]] uint32_t FreeSegmentContiguousMax() const noexcept;
    [[nodiscard]] uint32_t FreeTrackContiguousMax() const noexcept;
    [[nodiscard]] uint32_t FreeEventContiguousMax() const noexcept;

    void ReleaseOccupancyForRoot(uint32_t slot, uint32_t generation) noexcept;
    void ReleaseAdditiveForRoot(uint32_t slot, uint32_t generation) noexcept;
    [[nodiscard]] bool HasOccupancyConflict(const PropertyBindingKey& binding, uint32_t ignoreSlot,
                                            uint32_t ignoreGen) const noexcept;

    void RetireRootImmediate(uint32_t slot, uint32_t generation, IPropertyBridge* bridge = nullptr) noexcept;
    void RecomputeAdditiveProperty(const PropertyBindingKey& binding, IPropertyBridge& bridge) noexcept;
    void CommitQueuedCommands(const StepClock& clock, IPropertyBridge& bridge) noexcept;
    void ExecuteSubmitCommand(const PendingSubmitPayload& payload, const CommandQueueBuffer& srcQueue,
                              const StepClock& clock, IPropertyBridge& bridge) noexcept;
    void ExecuteControlCommand(const QueuedCommand& cmd, const StepClock& clock, IPropertyBridge& bridge) noexcept;

    [[nodiscard]] PropertyValue EvaluateTrackAt(const RootRow& root, const LiveTrack& track, uint32_t lapIndex,
                                                TimeNs localTimeNs, bool reversedOddLap, bool swapYoyo,
                                                bool incremental) const noexcept;
    [[nodiscard]] PropertyValue EvaluateSegmentValue(const LiveSegment& seg, const PropertyValue& baseVal,
                                                     uint32_t lapIndex, TimeNs localTimeNs, bool swapYoyo,
                                                     bool incremental, bool reverseTime) const noexcept;
    [[nodiscard]] bool CountCrossingEvents(const RootRow& root, TimeNs oldCursorNs, TimeNs newCursorNs,
                                           bool activating, bool completing, uint32_t& outCount) const noexcept;
    void EmitCrossingEvents(const RootRow& root, const StepClock& clock, TimeNs oldCursorNs, TimeNs newCursorNs,
                            TimeNs effectiveDtNs, bool activating, bool completing, uint32_t writeOffset,
                            uint32_t expectedCount) noexcept;
    void SortPublishedNotifications(uint32_t count) noexcept;

    [[nodiscard]] ReceiptEntry* FindReceipt(uint64_t requestId) noexcept;
    [[nodiscard]] const ReceiptEntry* FindReceipt(uint64_t requestId) const noexcept;
    [[nodiscard]] const ReceiptEntry* FindReceiptByDedupe(uint64_t dedupeKey) const noexcept;
    void SetReceipt(uint64_t requestId, uint64_t dedupeKey, ResolveStatus status, TweenHandle handle,
                    Error error) noexcept;

    AllocatorContext m_allocator{};
    TweenEngineConfig m_config{};
    bool m_initialized = false;
    bool m_inDispatch = false;

    uint64_t m_nextRequestId = 1;
    uint64_t m_nextCreateOrder = 1;
    uint64_t m_lastConsumedUpdateSequence = 0;
    bool m_hasConsumedAnySequence = false;

    // Slot table + freelist head.
    Array<SlotEntry> m_slots;
    uint32_t m_freeSlotHead = kInvalidIndex;
    uint32_t m_freeSlotCount = 0;
    uint32_t m_exhaustedSlotCount = 0;

    // Dense live roots.
    Array<RootRow> m_roots;

    // Stable backing pools for segments, tracks, events (so swap-remove of m_roots never moves segment memory).
    Array<LiveSegment> m_segments;
    uint32_t m_liveSegmentCount = 0;
    uint32_t m_segAllocCursor = 0;
    Array<LiveTrack> m_tracks;
    uint32_t m_liveTrackCount = 0;
    uint32_t m_trackAllocCursor = 0;
    Array<LiveEvent> m_events;
    uint32_t m_liveEventCount = 0;
    uint32_t m_eventAllocCursor = 0;

    // Property channel occupancy (O(1) absolute writers) & additive contributors.
    FlatHashMap<ChannelKey, OccupancyOwner> m_occupancy;
    Array<AdditiveEntry> m_additives;
    uint32_t m_activeAdditiveCount = 0;

    // Custom easing curve registry.
    Array<CustomCurveTable> m_customCurves;

    // Dual-buffered command queues: front is committed during Step, back captures re-entrant callback commands.
    CommandQueueBuffer m_commandQueues[2];
    uint8_t m_frontQueueIndex = 0;

    // Request receipt ring/table + O(1) requestId lookup.
    Array<ReceiptEntry> m_receipts;
    FlatHashMap<uint64_t, uint32_t> m_receiptIndex;
    uint32_t m_receiptWriteCursor = 0;

    // Pre-allocated per-step staging buffers (zero steady-state allocations).
    Array<CandidatePhase> m_candidates;
    Array<PropertyWriteItem> m_stagedWrites;
    Array<NotificationEvent> m_stagedNotifications;
    Array<TweenHandle> m_retireList;
    Array<uint32_t> m_replaceVictimSlots;
    Array<uint32_t> m_replaceVictimGens;
    Array<InvalidatedTargetRecord> m_invalidatedTargets;
    uint32_t m_invalidatedCursor = 0;
    uint32_t m_invalidatedCount = 0;

    // Counters.
    uint64_t m_totalSubmitted = 0;
    uint64_t m_totalRejected = 0;
    uint64_t m_totalCompleted = 0;
    uint64_t m_totalDroppedNotifications = 0;
};

} // namespace nova::tween
