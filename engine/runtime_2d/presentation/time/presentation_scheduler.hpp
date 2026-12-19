#pragma once

// P05 Dual-Page Callback Control Queue, Frozen Notification Dispatcher, Re-entrancy Boundary,
// Device Submission Recovery Ledger & Drain Completion Dedup.
// Implements time-events.md §3.2, §4.2, §5 and particle-runtime.md §2, §4.
// Strictly STL-free (ADR-0012), bounded storage, zero hot-path allocations.

#include "clock_domains.hpp"
#include "marker_crossing.hpp"
#include "time_types.hpp"

namespace nova::presentation::time {

// ============================================================================
// Dual-Page Callback Control Command Queue (Re-entrancy Write Boundary)
// ============================================================================

enum class ControlCommandKind : uint8_t {
    None = 0u,
    SetRate = 1u,
    SetLocalPaused = 2u,
    Restart = 3u,
    StopEmission = 4u,
    Cancel = 5u,
    Seek = 6u,
    Rebind = 7u,
    Release = 8u
};

struct ControlCommand {
    uint64_t requestId = 0u;
    PlaybackRootId target{};
    ControlCommandKind kind = ControlCommandKind::None;
    uint32_t rateFixed = kRateOne;
    int64_t seekTimeUnits = 0;
    uint64_t auxKey = 0u;
    bool flag = false; // e.g., paused / silentSeek / clearBacklog / keepTail
    uint32_t payloadOffset = 0u;
    uint32_t payloadSize = 0u;
};

struct ControlQueueConfig {
    size_t commandCapacityPerPage = kDefaultControlCommandCapacity;
    size_t payloadCapacityBytesPerPage = kDefaultPayloadCapacityBytes / 2u;
};

class ControlCommandDoubleBuffer {
public:
    static constexpr size_t kMaxCommandsPerPage = 256u;
    static constexpr size_t kMaxPayloadBytesPerPage = 16384u;

    ControlCommandDoubleBuffer() noexcept = default;

    [[nodiscard]] Result<void> Initialize(const ControlQueueConfig& config = {}) noexcept;
    void ClearAll() noexcept;

    // Enqueue a control command strictly into the NEXT-turn page (never mutates current active turn!).
    [[nodiscard]] Result<void> EnqueueForNextTurn(const ControlCommand& cmd, Span<const uint8_t> payload = {},
                                                  QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Transactional bookmark for a single callback invocation (rolls back ONLY commands from a faulted callback).
    struct CallbackBookmark {
        size_t commandCount = 0u;
        size_t payloadBytes = 0u;
    };
    [[nodiscard]] CallbackBookmark CaptureNextTurnBookmark() const noexcept;
    void RollbackNextTurnTo(CallbackBookmark bookmark) noexcept;

    // Flip pages at the start of the next presentation turn:
    // previous NextTurn page becomes frozen ActiveTurn input; previous ActiveTurn page becomes empty NextTurn buffer.
    void FlipForTurn() noexcept;

    [[nodiscard]] Span<const ControlCommand> ActiveTurnCommands() const noexcept;
    [[nodiscard]] Span<const uint8_t> ActiveTurnPayload(const ControlCommand& cmd) const noexcept;
    [[nodiscard]] size_t NextTurnCommandCount() const noexcept { return m_pages[NextPageIndex()].count; }
    [[nodiscard]] size_t NextTurnPayloadBytes() const noexcept { return m_pages[NextPageIndex()].payloadBytes; }
    [[nodiscard]] size_t CommandCapacity() const noexcept { return m_commandCapacity; }
    [[nodiscard]] size_t PayloadCapacityBytes() const noexcept { return m_payloadCapacity; }

private:
    struct Page {
        FixedArray<ControlCommand, kMaxCommandsPerPage> commands{};
        FixedArray<uint8_t, kMaxPayloadBytesPerPage> payload{};
        size_t count = 0u;
        size_t payloadBytes = 0u;
    };

    [[nodiscard]] size_t ActivePageIndex() const noexcept { return m_activePage; }
    [[nodiscard]] size_t NextPageIndex() const noexcept { return m_activePage ^ 1u; }

    Page m_pages[2]{};
    size_t m_activePage = 0u;
    size_t m_commandCapacity = kDefaultControlCommandCapacity;
    size_t m_payloadCapacity = kDefaultPayloadCapacityBytes / 2u;
    bool m_initialized = false;
};

// ============================================================================
// Frozen Notification Batch & Re-entrancy Guard (time-events.md §4.2)
// ============================================================================

// Exact deterministic sort key per time-events.md §4.2:
// (worldCreationOrder, domainOrder [World=0 < IndependentUI=1], crossingFraction, instanceCreationOrder,
//  trackOrSegmentOrder, sourceSequenceOrder).
struct NotificationSortKey {
    uint32_t worldCreationOrder = 0u;
    uint8_t domainOrder = 0u; // 0 = World / Presentation, 1 = Independent UI
    uint64_t crossingNum = 0u;
    uint64_t crossingDen = 1u;
    uint32_t instanceCreationOrder = 0u;
    uint32_t trackOrSegmentOrder = 0u;
    uint32_t sourceSequenceOrder = 0u;

    [[nodiscard]] constexpr int Compare(const NotificationSortKey& other) const noexcept {
        if (worldCreationOrder != other.worldCreationOrder) {
            return worldCreationOrder < other.worldCreationOrder ? -1 : 1;
        }
        if (domainOrder != other.domainOrder) {
            return domainOrder < other.domainOrder ? -1 : 1;
        }
        const int fracCmp = CompareFractions(crossingNum, crossingDen, other.crossingNum, other.crossingDen);
        if (fracCmp != 0) {
            return fracCmp;
        }
        if (instanceCreationOrder != other.instanceCreationOrder) {
            return instanceCreationOrder < other.instanceCreationOrder ? -1 : 1;
        }
        if (trackOrSegmentOrder != other.trackOrSegmentOrder) {
            return trackOrSegmentOrder < other.trackOrSegmentOrder ? -1 : 1;
        }
        if (sourceSequenceOrder != other.sourceSequenceOrder) {
            return sourceSequenceOrder < other.sourceSequenceOrder ? -1 : 1;
        }
        return 0;
    }
};

struct NotificationRecord {
    NotificationSortKey sortKey{};
    PlaybackRootId target{};
    uint64_t subscriptionGeneration = 0u;
    uint64_t scriptVersion = 0u;
    MarkerEventKind eventKind = MarkerEventKind::Marker;
    uint32_t markerId = 0u;
    int64_t unwrappedTimeUnits = 0;
    FactKey factKey{};
    uint32_t payloadOffset = 0u;
    uint32_t payloadSize = 0u;
    bool attempted = false;
    bool delivered = false;
    bool faulted = false;
    bool skippedStale = false;
};

struct DispatchSummary {
    size_t publishedCount = 0u;
    size_t attemptedCount = 0u;
    size_t deliveredCount = 0u;
    size_t skippedStaleCount = 0u;
    size_t faultedCount = 0u;
    size_t deferredCommandsEnqueued = 0u;
};

struct PresentationTurnConfig {
    size_t notificationCapacity = kDefaultNotificationCapacity;
    size_t notificationPayloadBytes = kDefaultPayloadCapacityBytes / 2u;
    ControlQueueConfig controlConfig{};
};

// Coordinates one presentation Update turn:
//   1. Flips dual-page control queue (previous callback writes become current turn's frozen input)
//   2. Stages candidate notifications with strict capacity preflight
//   3. Publishes & deterministically sorts frozen notification batch BEFORE invoking any user callback
//   4. Dispatches notifications with live-identity revalidation, attempted-before-call tracking,
//      fault isolation, next-turn-only command writes, and recursive re-entrancy rejection (InvalidState).
class PresentationTurnCoordinator {
public:
    static constexpr size_t kMaxNotifications = 512u;
    static constexpr size_t kMaxNotificationPayloadBytes = 32768u;

    using LiveIdentityValidator = bool (*)(const NotificationRecord& rec, void* userData) noexcept;
    using NotificationCallback = Result<void> (*)(const NotificationRecord& rec, Span<const uint8_t> payload,
                                                  PresentationTurnCoordinator& coordinator, void* userData) noexcept;

    PresentationTurnCoordinator() noexcept = default;

    [[nodiscard]] Result<void> Initialize(const PresentationTurnConfig& config = {}) noexcept;
    void Reset() noexcept;

    // Begin a presentation update turn. Rejects recursive calls (inUpdate or inDispatch) with InvalidState.
    [[nodiscard]] Result<void> BeginUpdateTurn(const WorldTimeObservation& obs) noexcept;

    // Stage a notification for the current turn (only valid between BeginUpdateTurn and PublishTurn).
    [[nodiscard]] Result<void> StageNotification(const NotificationRecord& rec, Span<const uint8_t> payload = {},
                                                 QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Abort the active unpublished turn (e.g. group preflight failure); zero notifications are dispatched.
    void AbortUpdateTurn() noexcept;

    // Atomically sort & publish all staged notifications. Must precede DispatchPublishedNotifications.
    [[nodiscard]] Result<void> PublishTurn() noexcept;

    // Dispatch published notifications in deterministic sorted order.
    // Re-entrant calls to BeginUpdateTurn / PublishTurn / DispatchPublishedNotifications return InvalidState.
    // All control commands written during callbacks go strictly into the NEXT-turn page.
    [[nodiscard]] Result<DispatchSummary> DispatchPublishedNotifications(LiveIdentityValidator validator,
                                                                         NotificationCallback callback,
                                                                         void* userData) noexcept;

    // Safe to call inside callbacks OR between turns: writes strictly to NEXT-turn control page.
    [[nodiscard]] Result<void> EnqueueControlForNextTurn(const ControlCommand& cmd, Span<const uint8_t> payload = {},
                                                         QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Active turn read-only views (frozen during the turn & dispatch).
    [[nodiscard]] Span<const ControlCommand> ActiveTurnControls() const noexcept {
        return m_controls.ActiveTurnCommands();
    }
    [[nodiscard]] Span<const NotificationRecord> PublishedNotifications() const noexcept {
        return m_published ? Span<const NotificationRecord>(m_notifications.Data(), m_notificationCount)
                           : Span<const NotificationRecord>{};
    }
    [[nodiscard]] const WorldTimeObservation& ActiveObservation() const noexcept { return m_activeObs; }
    [[nodiscard]] bool InUpdate() const noexcept { return m_inUpdate; }
    [[nodiscard]] bool InDispatch() const noexcept { return m_inDispatch; }
    [[nodiscard]] bool IsPublished() const noexcept { return m_published; }
    [[nodiscard]] size_t NextTurnControlCount() const noexcept { return m_controls.NextTurnCommandCount(); }
    [[nodiscard]] size_t NotificationCapacity() const noexcept { return m_notificationCapacity; }
    [[nodiscard]] size_t NotificationPayloadCapacityBytes() const noexcept { return m_notificationPayloadCapacity; }

private:
    void SortNotificationsDeterministic() noexcept;

    bool m_initialized = false;
    bool m_inUpdate = false;
    bool m_inDispatch = false;
    bool m_published = false;
    WorldTimeObservation m_activeObs{};

    size_t m_notificationCapacity = kDefaultNotificationCapacity;
    size_t m_notificationPayloadCapacity = kDefaultPayloadCapacityBytes / 2u;
    FixedArray<NotificationRecord, kMaxNotifications> m_notifications{};
    FixedArray<uint8_t, kMaxNotificationPayloadBytes> m_notificationPayload{};
    size_t m_notificationCount = 0u;
    size_t m_notificationPayloadBytes = 0u;

    ControlCommandDoubleBuffer m_controls{};
};

// ============================================================================
// Device Submission & Recovery Dedup Ledger (time-events.md §5 & particle-runtime.md §4)
// ============================================================================

struct DeviceGroupKey {
    uint64_t worldKey = 0u;
    uint32_t instanceSlot = 0u;
    uint32_t instanceGeneration = 0u;
    uint64_t playGeneration = 0u;
    uint32_t emitterGroupId = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return worldKey != 0u && instanceGeneration != 0u && playGeneration != 0u;
    }
    [[nodiscard]] constexpr bool operator==(const DeviceGroupKey& other) const noexcept = default;
};

struct DeviceAdvanceKey {
    uint64_t deviceEpoch = 0u;
    DeviceGroupKey group{};
    uint64_t firstStep = 0u;
    uint64_t lastStep = 0u;

    [[nodiscard]] constexpr bool IsValid() const noexcept {
        return deviceEpoch != 0u && group.IsValid() && firstStep > 0u && lastStep >= firstStep;
    }
    [[nodiscard]] constexpr bool operator==(const DeviceAdvanceKey& other) const noexcept = default;
};

enum class SubmitDecision : uint8_t {
    AllowRecord = 0u,         // Safe to record & submit this step range
    ReuseAcceptedOutput = 1u, // Already accepted (same key & digest) -> redraw ONLY, zero new dispatch
    BlockedIsolated = 2u      // Group isolated after unknown acceptance / DeviceLost -> rebuild required
};

enum class DeviceAdvanceStatus : uint8_t {
    Empty = 0u,
    RejectedBeforeSubmit = 1u,
    Accepted = 2u,
    InvalidatedByLoss = 3u
};

class DeviceAdvanceLedger {
public:
    static constexpr size_t kMaxEntries = kDefaultDeviceLedgerCapacity;
    static constexpr size_t kMaxGroups = 64u;

    DeviceAdvanceLedger() noexcept = default;

    void Reset() noexcept;

    // Query whether a step range can be recorded, must reuse accepted output, or is blocked by isolation.
    // Returns ErrorCode::DuplicateKey if the exact DeviceAdvanceKey exists with a DIFFERENT inputDigest.
    [[nodiscard]] Result<SubmitDecision> EvaluateSubmission(const DeviceAdvanceKey& key,
                                                            uint64_t inputDigest) const noexcept;

    // Signal 1: Rejected before GPU submission (preflight failed / explicitly unsubmitted).
    // Preserves range so exact retry can re-record.
    [[nodiscard]] Result<void> RecordPreflightRejected(const DeviceAdvanceKey& key, uint64_t inputDigest) noexcept;

    // Signal 2: GPU accepted the submission (records acceptedSeq and completionFence).
    [[nodiscard]] Result<void> RecordAccepted(const DeviceAdvanceKey& key, uint64_t inputDigest, uint64_t acceptedSeq,
                                              uint64_t completionFence) noexcept;

    // Signal 2b: Present failed or frame slot busy AFTER acceptance -> keeps Accepted status; redraw reuses output.
    [[nodiscard]] Result<void> RecordPresentFailed(const DeviceAdvanceKey& key) noexcept;

    // Signal 3: Partial submit, unknown acceptance, or DeviceLost -> freezes & isolates group, invalidates old epoch.
    [[nodiscard]] Result<void> RecordUnknownOrDeviceLost(const DeviceGroupKey& group,
                                                         uint64_t lostDeviceEpoch) noexcept;

    // Rebuild an isolated group under a strictly newer deviceEpoch.
    // If rebuildSucceeded == false, group remains isolated until a later rebuild succeeds.
    [[nodiscard]] Result<void> TryRebuildGroup(const DeviceGroupKey& group, uint64_t newDeviceEpoch,
                                               bool rebuildSucceeded) noexcept;

    [[nodiscard]] bool IsGroupIsolated(const DeviceGroupKey& group) const noexcept;
    [[nodiscard]] uint64_t ActiveGroupEpoch(const DeviceGroupKey& group) const noexcept;
    [[nodiscard]] uint64_t PreflightRejectCount() const noexcept { return m_preflightRejectCount; }
    [[nodiscard]] uint64_t EffectiveAcceptCount() const noexcept { return m_effectiveAcceptCount; }
    [[nodiscard]] uint64_t PresentFailureCount() const noexcept { return m_presentFailureCount; }
    [[nodiscard]] uint64_t FailedRebuildCount() const noexcept { return m_failedRebuildCount; }
    [[nodiscard]] uint64_t SuccessfulRebuildCount() const noexcept { return m_successfulRebuildCount; }

private:
    struct Entry {
        DeviceAdvanceKey key{};
        uint64_t inputDigest = 0u;
        uint64_t acceptedSeq = 0u;
        uint64_t completionFence = 0u;
        DeviceAdvanceStatus status = DeviceAdvanceStatus::Empty;
    };

    struct GroupState {
        DeviceGroupKey group{};
        uint64_t activeDeviceEpoch = 0u;
        bool isolated = false;
        bool historicalNotificationsSuppressed = false;
        bool occupied = false;
    };

    [[nodiscard]] Entry* FindEntry(const DeviceAdvanceKey& key) noexcept;
    [[nodiscard]] const Entry* FindEntry(const DeviceAdvanceKey& key) const noexcept;
    [[nodiscard]] GroupState* FindOrCreateGroup(const DeviceGroupKey& group) noexcept;
    [[nodiscard]] const GroupState* FindGroup(const DeviceGroupKey& group) const noexcept;

    FixedArray<Entry, kMaxEntries> m_entries{};
    size_t m_entryCount = 0u;
    FixedArray<GroupState, kMaxGroups> m_groups{};
    size_t m_groupCount = 0u;

    uint64_t m_preflightRejectCount = 0u;
    uint64_t m_effectiveAcceptCount = 0u;
    uint64_t m_presentFailureCount = 0u;
    uint64_t m_failedRebuildCount = 0u;
    uint64_t m_successfulRebuildCount = 0u;
};

// ============================================================================
// Drain Latch & Completion Notification Dedup (particle-runtime.md §4)
// ============================================================================

class DrainCompletionTracker {
public:
    static constexpr size_t kMaxTracked = kDefaultDrainTrackerCapacity;

    DrainCompletionTracker() noexcept = default;

    void Reset() noexcept;

    // Register or refresh a playback root instance for drain tracking.
    [[nodiscard]] Result<void> RegisterInstance(const PlaybackRootId& id) noexcept;

    // Latch first drain step (idempotent: later/duplicate summaries never overwrite firstDrainStep
    // and never reset completionDispatched!).
    [[nodiscard]] Result<void> LatchDrainStep(const PlaybackRootId& id, uint64_t drainStep) noexcept;

    // Cancel before completion merge -> suppresses Complete notification (0 dispatches).
    void CancelInstance(const PlaybackRootId& id) noexcept;

    // Attempt to consume the single completion notification on the owner thread.
    // Verifies live slotGeneration & playGeneration (rejects late summary after slot reuse or restart!).
    // Atomically sets completionDispatched = true BEFORE returning true.
    [[nodiscard]] bool TryConsumeCompletion(const PlaybackRootId& id, uint32_t liveSlotGeneration,
                                            uint64_t livePlayGeneration, uint64_t& outFirstDrainStep) noexcept;

    // Device loss / rebuild notifies tracker; NEVER resets an already-dispatched completion flag.
    void NotifyDeviceRebuilt(uint64_t worldKey) noexcept;

    [[nodiscard]] bool IsDrained(const PlaybackRootId& id) const noexcept;
    [[nodiscard]] bool IsCompletionDispatched(const PlaybackRootId& id) const noexcept;
    [[nodiscard]] uint64_t FirstDrainStep(const PlaybackRootId& id) const noexcept;
    [[nodiscard]] uint64_t TotalDispatchedCount() const noexcept { return m_totalDispatched; }
    [[nodiscard]] uint64_t IgnoredDuplicateOrStaleCount() const noexcept { return m_ignoredCount; }

private:
    struct Record {
        PlaybackRootId id{};
        uint64_t firstDrainStep = 0u;
        bool drained = false;
        bool canceled = false;
        bool completionDispatched = false;
        bool occupied = false;
    };

    [[nodiscard]] Record* FindRecord(const PlaybackRootId& id) noexcept;
    [[nodiscard]] const Record* FindRecord(const PlaybackRootId& id) const noexcept;

    FixedArray<Record, kMaxTracked> m_records{};
    size_t m_count = 0u;
    uint64_t m_totalDispatched = 0u;
    uint64_t m_ignoredCount = 0u;
};

} // namespace nova::presentation::time
