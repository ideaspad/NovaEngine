#pragma once

#include <stddef.h>
#include <stdint.h>

#include "compute_plan.hpp"
#include "device/handles.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"

namespace nova::vfx::compute {

inline constexpr uint32_t kDefaultAsyncSummaryRingCapacity = 8u;
inline constexpr uint32_t kMaxAsyncSummaryRingCapacity = 32u;

// Inputs checked at the end of EVERY substep after death, allocation, cascade, and trail expiry
// (particle-runtime.md §4).
struct DrainCheckInputs {
    uint64_t substepIndex = 0u;
    bool hasFutureScheduledEmission = false;
    bool hasPendingDelayedControl = false;
    bool loopingActive = false;
    uint32_t aliveParticles = 0u;
    uint32_t pendingCascadeEvents = 0u;
    uint32_t liveTrailPoints = 0u;
    // Informational visibility flags (MUST NOT trigger drain latch!).
    bool allOffscreen = false;
    bool zeroAlpha = false;
    bool zeroVisibleSegments = false;
};

// Resident per-group drain latch stored in the GPU group header and copied across subsequent substeps.
struct GroupDrainLatch {
    uint32_t groupId = 0u;
    bool latched = false;
    uint64_t firstDrainStep = 0u;
    uint32_t errorBits = 0u;

    void Reset(uint32_t id = 0u) noexcept {
        groupId = id;
        latched = false;
        firstDrainStep = 0u;
        errorBits = 0u;
    }

    // Evaluates drain at end of substep. Preserves firstDrainStep once latched.
    void EvaluateSubstep(const DrainCheckInputs& inputs) noexcept;
};

// Fixed-size async completion summary copied from GPU group state to host-readable ring
// (particle-runtime.md §4.1). Full device/world/submit identity is tracked on the host ticket.
struct ComputeCompletionSummary {
    uint32_t groupId = 0u;
    uint32_t playGeneration = 0u;
    uint64_t advanceSeq = 0u;
    uint64_t submitId = 0u;
    uint32_t drained = 0u; // 0 = not drained, 1 = latched
    uint32_t errorBits = 0u;
    uint64_t firstDrainStep = 0u;
};

static_assert(sizeof(ComputeCompletionSummary) == 40u, "ComputeCompletionSummary fixed-size layout check");

enum class AsyncSummarySlotState : uint8_t {
    Free = 0u,
    InFlightGpu = 1u,
    HostReadable = 2u,
};

struct AsyncSummaryTicket {
    uint32_t slotIndex = 0u;
    uint64_t deviceGeneration = 0u;
    uint64_t worldKey = 0u;
    uint64_t instanceId = 0u;
    uint32_t playGeneration = 0u;
    uint64_t submitId = 0u;
    rhi::SubmissionToken completionToken{};
    ComputeCompletionSummary payload{};
    AsyncSummarySlotState state = AsyncSummarySlotState::Free;
};

enum class InstanceCompletionStatus : uint8_t {
    Running = 0u,
    UnknownPendingReceipt = 1u,
    Completed = 2u,
    Canceled = 3u,
};

enum class SlotReuseBlockReason : uint8_t {
    Safe = 0u,
    NotInitialized = 1u,
    GroupStillRunning = 2u,
    PendingAsyncSummaryInFlight = 3u,
    PendingSummaryRetry = 4u,
    PostDispatchDrawFailed = 5u,
    DeviceLostPendingRebuild = 6u,
};

struct SlotReuseSafetyReport {
    bool safeToReuse = false;
    SlotReuseBlockReason blockReason = SlotReuseBlockReason::NotInitialized;
    uint32_t inFlightTicketCount = 0u;
    uint64_t highestPendingFence = 0u;
    uint64_t failedDrawSubmitId = 0u;
};

struct DrainCoordinatorCounters {
    uint64_t summariesEnqueued = 0u;
    uint64_t summariesDelayedRingFull = 0u;
    uint64_t summariesConsumed = 0u;
    uint64_t completionNotificationsDispatched = 0u;
    uint64_t deduplicatedSummaries = 0u;
    uint64_t stalePlayGenRejected = 0u;
    uint64_t staleDeviceGenRejected = 0u;
    uint64_t canceledSuppressed = 0u;
    uint64_t rebuildHistorySuppressed = 0u;
    uint64_t ticketsInvalidatedOnDeviceLost = 0u;
    uint64_t lastReclaimToken = 0u;
    uint64_t staleSlotReuseRejected = 0u;
    uint64_t postDispatchDrawFailuresRecorded = 0u;
    uint64_t staleTicketsReclaimed = 0u;
};

// Bounded async summary ring (particle-runtime.md §4.2).
// When full, preserves latched state on the GPU and defers copy without blocking or overwriting in-flight slots.
class AsyncSummaryRing {
public:
    AsyncSummaryRing() noexcept = default;

    [[nodiscard]] Result<void> Initialize(uint32_t capacity = kDefaultAsyncSummaryRingCapacity) noexcept;
    void Reset() noexcept;

    [[nodiscard]] uint32_t Capacity() const noexcept { return m_capacity; }
    [[nodiscard]] uint32_t OccupiedCount() const noexcept { return m_occupied; }
    [[nodiscard]] bool IsFull() const noexcept { return m_occupied >= m_capacity; }

    // Attempts to enqueue a non-blocking async summary copy.
    // Returns false (without mutating existing in-flight slots) if the ring is full.
    [[nodiscard]] bool TryEnqueue(uint64_t deviceGeneration, uint64_t worldKey, uint64_t instanceId,
                                  const ComputeCompletionSummary& summary,
                                  rhi::SubmissionToken completionToken) noexcept;

    // Marks in-flight entries whose completionToken.value <= completedFenceValue (matching epoch) as HostReadable.
    void MarkFenceCompleted(uint32_t deviceEpoch, uint64_t completedFenceValue) noexcept;

    // Pops the next HostReadable ticket (oldest slot first). Returns false if none ready.
    [[nodiscard]] bool TryPopReadable(AsyncSummaryTicket& outTicket) noexcept;

    // Invalidates all tickets belonging to an obsolete deviceGeneration (e.g. device lost).
    [[nodiscard]] uint64_t InvalidateDeviceGeneration(uint64_t lostDeviceGeneration) noexcept;

    // Inspects active in-flight / unread tickets for slot-reuse safety checks.
    [[nodiscard]] uint32_t CountPendingForInstance(uint64_t worldKey, uint64_t instanceId,
                                                   uint32_t playGeneration) const noexcept;
    [[nodiscard]] uint64_t HighestPendingFenceValue(uint32_t deviceEpoch) const noexcept;

    // Reclaims ONLY fence-completed tickets belonging to older playGenerations without touching active/in-flight slots.
    [[nodiscard]] uint64_t ReclaimCompletedStaleTickets(uint64_t worldKey, uint64_t instanceId,
                                                        uint32_t activePlayGeneration, uint32_t deviceEpoch,
                                                        uint64_t completedFenceValue) noexcept;

private:
    uint32_t m_capacity = 0u;
    uint32_t m_occupied = 0u;
    uint32_t m_writeCursor = 0u;
    uint32_t m_readCursor = 0u;
    FixedArray<AsyncSummaryTicket, kMaxAsyncSummaryRingCapacity> m_slots{};
};

// Tracks per-group drain latches, bounded async confirmation, one-shot completion dispatch,
// cancellation, slot reuse, and device-lost/rebuild deduplication for one effect instance.
class DrainCompletionCoordinator {
public:
    DrainCompletionCoordinator() noexcept = default;

    [[nodiscard]] Result<void> Initialize(uint64_t worldKey, uint64_t instanceId, uint32_t playGeneration,
                                          uint64_t deviceGeneration, uint32_t groupCount,
                                          uint32_t summaryRingCapacity = kDefaultAsyncSummaryRingCapacity) noexcept;

    // Begins a fresh playback generation on the same slot (for slot reuse / replay).
    // Preserves counters while cleanly isolating old-generation late summaries.
    [[nodiscard]] Result<void> ResetForNewPlayGeneration(uint64_t worldKey, uint64_t instanceId,
                                                         uint32_t newPlayGeneration, uint64_t deviceGeneration,
                                                         uint32_t groupCount) noexcept;

    // Updates one group's GPU-side latch at the end of a substep.
    void RecordGroupSubstep(uint32_t groupIndex, const DrainCheckInputs& inputs) noexcept;

    // Attempts to enqueue async summary copies for all groups after a submit (or during zero-step poll).
    // If ring is full, marks pendingRetry = true without losing the latched step.
    void TrySubmitSummaries(uint64_t advanceSeq, uint64_t submitId, rhi::SubmissionToken completionToken,
                            bool suppressHistoryNotifications = false) noexcept;

    // Advances GPU fence completion and consumes ready summaries (works even on zero-step / hidden window).
    // Returns true ONLY on the exact single transition when the completion callback is dispatched.
    [[nodiscard]] bool PollAndConsume(uint32_t deviceEpoch, uint64_t completedFenceValue,
                                      uint64_t& outCompletedStep) noexcept;

    // Directly feeds an external/duplicate/late summary record for dedup & stale-ticket testing.
    [[nodiscard]] bool ConsumeSummaryTicket(const AsyncSummaryTicket& ticket, uint64_t& outCompletedStep) noexcept;

    // Cancels the current playGeneration before completion is dispatched (suppresses callback -> 0 notifications).
    void Cancel() noexcept;

    // Handles device loss: invalidates old device-generation tickets and moves to nextDeviceGeneration on rebuild.
    void OnDeviceLost() noexcept;
    void OnDeviceRebuilt(uint64_t nextDeviceGeneration) noexcept;

    // Tracks post-dispatch draw/present failure so stale slot reuse is blocked until resolved.
    void MarkPostDispatchDrawFailed(uint64_t submitId) noexcept;
    void ResolvePostDispatchDrawFailure(uint64_t submitId) noexcept;
    [[nodiscard]] bool HasUnresolvedDrawFailure() const noexcept { return m_postDispatchDrawFailed; }

    // Evaluates whether this effect instance slot is safe to reclaim/reuse for a new playGeneration.
    [[nodiscard]] SlotReuseSafetyReport CheckSlotReuseSafety(uint32_t deviceEpoch,
                                                             uint64_t completedFenceValue) const noexcept;

    // Guarded slot reuse: rejects with ErrorCode::InvalidState when delayed completion, pending summary retry,
    // unresolved post-dispatch draw failure, or device loss prevents safe slot reuse.
    [[nodiscard]] Result<void> TryReuseSlotForNewPlayGeneration(uint64_t worldKey, uint64_t instanceId,
                                                                uint32_t newPlayGeneration, uint64_t deviceGeneration,
                                                                uint32_t groupCount, uint32_t deviceEpoch,
                                                                uint64_t completedFenceValue) noexcept;

    // Controls history notification suppression during continuous-recovery replay.
    void SetSuppressHistoryNotifications(bool suppress) noexcept { m_suppressHistoryNotifications = suppress; }

    [[nodiscard]] InstanceCompletionStatus Status() const noexcept;
    [[nodiscard]] bool HasDispatchedCompletion() const noexcept { return m_completionDispatched; }
    [[nodiscard]] bool IsCanceled() const noexcept { return m_canceled; }
    [[nodiscard]] uint64_t ConfirmedCompletionStep() const noexcept { return m_confirmedCompletionStep; }
    [[nodiscard]] uint64_t ActiveDeviceGeneration() const noexcept { return m_deviceGeneration; }
    [[nodiscard]] uint32_t ActivePlayGeneration() const noexcept { return m_playGeneration; }
    [[nodiscard]] const GroupDrainLatch& GroupLatch(uint32_t groupIndex) const noexcept {
        return m_groupLatches[groupIndex];
    }
    [[nodiscard]] bool HasPendingSummaryRetry() const noexcept { return m_hasPendingRetry; }
    [[nodiscard]] const DrainCoordinatorCounters& Counters() const noexcept { return m_counters; }
    [[nodiscard]] const AsyncSummaryRing& SummaryRing() const noexcept { return m_ring; }

private:
    uint64_t m_worldKey = 0u;
    uint64_t m_instanceId = 0u;
    uint32_t m_playGeneration = 0u;
    uint64_t m_deviceGeneration = 0u;
    uint32_t m_groupCount = 0u;

    bool m_initialized = false;
    bool m_canceled = false;
    bool m_completionDispatched = false;
    bool m_suppressHistoryNotifications = false;
    bool m_hasPendingRetry = false;
    bool m_postDispatchDrawFailed = false;
    bool m_deviceLost = false;
    uint64_t m_failedDrawSubmitId = 0u;
    uint64_t m_highestSubmittedFence = 0u;
    uint64_t m_confirmedCompletionStep = 0u;

    FixedArray<GroupDrainLatch, kMaxComputeDependencyGroups> m_groupLatches{};
    FixedArray<bool, kMaxComputeDependencyGroups> m_groupConfirmed{};
    FixedArray<uint64_t, kMaxComputeDependencyGroups> m_groupConfirmedStep{};
    FixedArray<bool, kMaxComputeDependencyGroups> m_groupSummaryPendingRetry{};

    AsyncSummaryRing m_ring{};
    DrainCoordinatorCounters m_counters{};
};

} // namespace nova::vfx::compute
