#pragma once

#include <cstddef>
#include <cstdint>

#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "target_types.hpp"

namespace nova::presentation::targets {

// Epoch- and queue-scoped GPU fence completion oracle (target-backends.md §6, §7).
// Tokens from a different deviceEpoch NEVER match or complete under the current epoch.
class FenceCompletionState {
public:
    static constexpr size_t kMaxTrackedQueues = 8;

    explicit FenceCompletionState(uint32_t initialEpoch = 1u) noexcept : m_currentEpoch(initialEpoch) {}

    [[nodiscard]] uint32_t CurrentDeviceEpoch() const noexcept { return m_currentEpoch; }

    // Advances to a new device epoch on device-lost recovery; clears all old-epoch completions.
    void ResetForNewEpoch(uint32_t newEpoch) noexcept;

    // Marks all tokens <= completedValue on (deviceEpoch, queueId) as complete.
    // Ignores updates whose deviceEpoch != currentEpoch.
    void MarkQueueCompleted(uint32_t deviceEpoch, uint32_t queueId, uint64_t completedValue) noexcept;

    // Returns true ONLY when token.deviceEpoch == currentEpoch AND queue completedValue >= token.value.
    // Invalid/unset tokens (value == 0) return true only if deviceEpoch == 0.
    [[nodiscard]] bool IsComplete(SubmissionFenceToken token) const noexcept;

private:
    struct QueueProgress {
        bool occupied = false;
        uint32_t queueId = 0u;
        uint64_t completedValue = 0u;
    };

    uint32_t m_currentEpoch = 1u;
    FixedArray<QueueProgress, kMaxTrackedQueues> m_queues{};
};

// Captured after submission. An attempt alone is not a unique candidate identity.
struct TargetPublishRequest {
    LogicalTargetHandle handle{};
    uint64_t frameAttempt = 0u;
    SubmissionFenceToken submitToken{};
    PhysicalAllocationId physicalAllocId{};
    uint64_t contentVersion = 0u;
};

// State of a physical pool slot backing persistent/transient RenderTextures.
enum class PhysicalSlotState : uint8_t {
    Free = 0,
    ActivePublished = 1,
    ActiveCandidate = 2,
    Retiring = 3,
    IdleReusable = 4,
};

// State of an async GPU readback ticket (camera-target.md §6, target-backends.md §6).
enum class ReadbackTicketState : uint8_t {
    Empty = 0,
    Reserved = 1,
    Recorded = 2,
    Submitted = 3,
    Ready = 4,
    Delivered = 5,
    Canceled = 6,
    Failed = 7,
};

// Metadata delivered alongside tightly packed top-row-first RGBA8 pixels.
struct ReadbackDeliveryMeta {
    uint64_t requestSeq = 0u;
    uint64_t sessionId = 0u;
    uint64_t worldKey = 0u;
    uint64_t callerId = 0u;
    LogicalTargetHandle targetHandle{};
    uint64_t bindingSeq = 0u;
    uint64_t contentVersion = 0u;
    uint32_t deviceEpoch = 0u;
    uint64_t frameAttempt = 0u;
    uint64_t tickIndex = 0u;
    PixelSubRect region{};
    TargetFormat format = TargetFormat::RGBA8Unorm;
    TargetColorEncoding encoding = TargetColorEncoding::Linear;
    TargetAlphaMode alphaMode = TargetAlphaMode::Premultiplied;
    uint64_t sourceRowPitchBytes = 0u;
    uint64_t outputRowPitchBytes = 0u;
    uint64_t outputByteSize = 0u;
};

// Pool & readback budget configuration (camera-target.md §4, §6).
struct RenderTexturePoolConfig {
    uint32_t maxLogicalTargets = 32u;
    uint32_t maxPhysicalSlots = 32u;
    uint64_t maxResidentBytes = UINT64_C(64) * 1024u * 1024u;
    uint32_t maxInFlightReadbacks = 8u;
    uint64_t maxReadbackStagingBytes = UINT64_C(8) * 1024u * 1024u;
    uint64_t maxPendingDeliveryBytes = UINT64_C(8) * 1024u * 1024u;
    uint32_t initialDeviceEpoch = 1u;
};

// Live pool accounting & diagnostics (camera-target.md §6, target-backends.md §7).
struct RenderTexturePoolStats {
    uint32_t currentDeviceEpoch = 1u;
    uint32_t activeLogicalCount = 0u;
    uint32_t activePublishedPhysicalCount = 0u;
    uint32_t activeCandidatePhysicalCount = 0u;
    uint32_t retiringPhysicalCount = 0u;
    uint32_t idleReusablePhysicalCount = 0u;
    uint32_t activeLeaseCount = 0u;
    uint64_t residentBytes = 0u;
    uint64_t peakResidentBytes = 0u;
    uint64_t stagingBytesInUse = 0u;
    uint64_t peakStagingBytes = 0u;
    uint64_t pendingDeliveryBytes = 0u;
    uint32_t inFlightReadbackCount = 0u;
    uint32_t peakInFlightReadbacks = 0u;
    uint64_t poolHitCount = 0u;
    uint64_t poolMissCount = 0u;
    uint64_t rejectedAcquireCount = 0u;
    uint64_t canceledReadbackCount = 0u;
    uint64_t deliveredReadbackCount = 0u;
    ErrorCode firstError = ErrorCode::Ok;
    uint64_t firstErrorFrameAttempt = 0u;
};

// Receipt returned on Create/Resize/Write commands (camera-target.md §4).
struct TargetCommandReceipt {
    uint64_t commandSeq = 0u;
    LogicalTargetHandle handle{};
    uint64_t descRevision = 0u;
    uint64_t bindingSeq = 0u;
    uint64_t contentVersion = 0u;
    PhysicalAllocationId physicalAllocId{};
    bool readable = false;
};

// Manages project-level persistent & transient RenderTextures, logical handle generations,
// cross-frame version tracking, double-buffered history swap, candidate-slot resize/rollback,
// fence-gated physical pool reuse, async readback ticket queue & cancellation, and
// surface-lost / device-lost recovery (camera-target.md §4-§6, target-backends.md §6-§7).
class RenderTexturePool {
public:
    static constexpr size_t kMaxLogicalSlots = 32;
    static constexpr size_t kMaxPhysicalSlots = 32;
    static constexpr size_t kMaxActiveLeases = 64;
    static constexpr size_t kMaxReadbackTickets = 16;
    static constexpr size_t kMaxQueuesPerSlot = 4;

    RenderTexturePool() noexcept = default;

    [[nodiscard]] Result<void> Initialize(const RenderTexturePoolConfig& config,
                                          const TargetDeviceCapabilities& caps) noexcept;

    // Test/fault-injection hook: forces next physical allocation to fail with OutOfMemory.
    void InjectNextAllocationFailure(bool failOnce) noexcept { m_injectNextAllocOom = failOnce; }

    // ---- Logical RenderTexture Lifecycle ------------------------------------

    // Creates a logical target handle (worldKey, slot, generation).
    // Creation succeeds as addressable ONLY; content is NOT readable until first PublishCandidate!
    [[nodiscard]] Result<TargetCommandReceipt> CreateTarget(uint64_t worldKey, const RenderTextureDesc& desc,
                                                            uint64_t commandSeq = 0u) noexcept;

    // Begins a candidate write (for initial draw, normal update, or transactional resize).
    // Allocates an independent candidate physical slot without destroying the currently published slot!
    // Assigns a monotonic contentVersion (failed writes leave version holes).
    [[nodiscard]] Result<TargetCommandReceipt> BeginCandidateWrite(uint64_t worldKey, LogicalTargetHandle handle,
                                                                   uint64_t frameAttempt,
                                                                   const RenderTextureDesc* optionalNewDesc = nullptr,
                                                                   const FenceCompletionState* fences = nullptr) noexcept;

    // Publishes or rolls back the pending candidate write on frame boundary.
    // - presentedOk == true: atomically publishes new contentVersion (and descRevision on resize),
    //   swaps history front/back for HistoryDoubleBuffered targets, cancels undelivered readbacks
    //   bound to old bindingSeq (on resize), and moves old physical allocation to Retiring.
    // - presentedOk == false: discards candidate without touching published content or history;
    //   retires candidate physical slot on submitToken (if submitted).
    [[nodiscard]] Result<TargetCommandReceipt> PublishCandidate(uint64_t worldKey, LogicalTargetHandle handle,
                                                                uint64_t frameAttempt, SubmissionFenceToken submitToken,
                                                                bool presentedOk,
                                                                const FenceCompletionState* fences = nullptr) noexcept;

    // Single render-thread writer. On failure every candidate remains pending for
    // retry or explicit rollback. The empty batch is a no-op for an initialized world.
    [[nodiscard]] Result<void> PublishCandidateBatch(uint64_t worldKey, Span<const TargetPublishRequest> requests,
                                                     const FenceCompletionState* fences = nullptr) noexcept;

    // Destroys a logical target: immediately closes handle lookup (subsequent calls -> InvalidHandle),
    // cancels undelivered readback tickets for this handle, and retires physical allocations once
    // all active leases and GPU fences complete. Next allocation in the slot increments generation.
    [[nodiscard]] Result<void> DestroyTarget(uint64_t worldKey, LogicalTargetHandle handle,
                                             SubmissionFenceToken lastUseToken = SubmissionFenceToken{}) noexcept;

    // Destroys all targets, leases, and readback tickets belonging to `worldKey`.
    void DestroyWorld(uint64_t worldKey) noexcept;

    // Queries published (or candidate / history-front) version identity.
    // Returns CrossContext on world mismatch, InvalidHandle on destroyed/stale handle,
    // InvalidState if valid handle has no published content yet.
    [[nodiscard]] Result<TargetVersionIdentity> QueryPublishedVersion(uint64_t worldKey,
                                                                      LogicalTargetHandle handle) const noexcept;
    [[nodiscard]] Result<TargetVersionIdentity> QueryCandidateVersion(uint64_t worldKey,
                                                                      LogicalTargetHandle handle) const noexcept;
    [[nodiscard]] Result<TargetVersionIdentity> QueryHistoryFrontVersion(uint64_t worldKey,
                                                                         LogicalTargetHandle handle) const noexcept;
    [[nodiscard]] Result<RenderTextureDesc> QueryTargetDesc(uint64_t worldKey,
                                                            LogicalTargetHandle handle) const noexcept;

    // ---- Transient Physical Pool Acquire/Release (Fence-Gated Reuse) --------

    // Acquires a fence-gated transient physical slot matching exact layout, usage, and deviceEpoch.
    // Never reuses a slot while its fence is incomplete or activeLeaseCount > 0.
    [[nodiscard]] Result<PhysicalAllocationId> AcquireTransient(const RenderTextureDesc& desc,
                                                                const FenceCompletionState& fences,
                                                                uint64_t frameAttempt = 0u) noexcept;
    [[nodiscard]] Result<void> ReleaseTransient(PhysicalAllocationId allocId,
                                                SubmissionFenceToken retireToken) noexcept;

    // ---- Frame Leases -------------------------------------------------------

    [[nodiscard]] Result<FrameLease> AcquireLease(uint64_t worldKey, LogicalTargetHandle handle, uint64_t frameAttempt,
                                                  LeaseAccessKind access, bool bindCandidate = false) noexcept;
    [[nodiscard]] Result<void> ValidateLease(uint64_t worldKey, const FrameLease& lease) const noexcept;
    [[nodiscard]] Result<void> CommitLease(uint64_t leaseId, SubmissionFenceToken useToken) noexcept;
    [[nodiscard]] Result<void> ReleaseLease(uint64_t leaseId,
                                            SubmissionFenceToken optionalUseToken = SubmissionFenceToken{}) noexcept;
    void AbortUncommittedFrame(uint64_t frameAttempt) noexcept;

    // ---- Async Readback Tickets & Cancellation ------------------------------

    // Reserves an async readback ticket locking the exact (physicalAllocId, contentVersion, bindingSeq, epoch).
    // Checks CopySrc usage, async readback capability, bounds, footprint overflow, and ticket/staging/delivery caps.
    [[nodiscard]] Result<uint64_t> RequestReadback(uint64_t worldKey, LogicalTargetHandle handle, uint64_t sessionId,
                                                   uint64_t callerId, PixelSubRect region, uint64_t frameAttempt,
                                                   uint64_t tickIndex, bool bindCandidate = false) noexcept;

    [[nodiscard]] Result<void> MarkReadbackRecorded(uint64_t requestSeq) noexcept;

    // Marks ticket submitted with its copy fence token and optional staging buffer bytes
    // (row-padded per footprint) for deterministic CPU extraction verification.
    [[nodiscard]] Result<void> MarkReadbackSubmitted(uint64_t requestSeq, SubmissionFenceToken copyFenceToken,
                                                     Span<const uint8_t> stagingSourceBytes = Span<const uint8_t>()) noexcept;

    // Cancels a readback ticket:
    // - Reserved/Recorded (unsubmitted): frees staging/delivery reservations & lease immediately.
    // - Submitted/Ready: stops logical delivery immediately; keeps physical lease & staging until GPU fence finishes.
    [[nodiscard]] Result<void> CancelReadback(uint64_t requestSeq) noexcept;
    void CancelReadbacksForCaller(uint64_t worldKey, uint64_t callerId) noexcept;

    // Non-blocking completion poll (supports out-of-order completion by requestSeq!).
    // Transitions ready submitted tickets to Ready, and reclaims canceled tickets & retiring physical slots
    // whose GPU fences have completed under the current deviceEpoch.
    void PollCompletions(const FenceCompletionState& fences) noexcept;

    // Re-verifies session, world, caller, bindingSeq, deviceEpoch, and ticket state before delivering
    // tightly packed top-row-first premultiplied RGBA8 bytes (stripping per-row alignment padding).
    // Delivers AT MOST ONCE; releases delivery slot & physical lease upon delivery.
    [[nodiscard]] Result<ReadbackDeliveryMeta> TryDeliverReadback(uint64_t requestSeq, uint64_t expectedSessionId,
                                                                  uint64_t expectedWorldKey, uint64_t expectedCallerId,
                                                                  uint64_t expectedBindingSeq,
                                                                  Span<uint8_t> outTightPixels) noexcept;

    [[nodiscard]] ReadbackTicketState GetReadbackState(uint64_t requestSeq) const noexcept;
    [[nodiscard]] Result<ReadbackFootprint> GetReadbackFootprint(uint64_t requestSeq) const noexcept;

    // ---- Surface Lost & Device Lost Recovery --------------------------------

    // Surface lost suspends main-surface publishing while keeping independent valid offscreen targets intact.
    void OnSurfaceLost() noexcept { m_surfaceSuspended = true; }
    void OnSurfaceRestored() noexcept { m_surfaceSuspended = false; }
    [[nodiscard]] bool IsSurfaceSuspended() const noexcept { return m_surfaceSuspended; }

    // Device lost closes ALL old-epoch readback tickets, marks all published/history content invalid
    // (preserving CPU RenderTextureDesc & logical handles), isolates old-epoch physical pool entries,
    // and advances the pool to `newDeviceEpoch`.
    [[nodiscard]] Result<void> OnDeviceLost(uint32_t newDeviceEpoch, FenceCompletionState* optionalFences = nullptr) noexcept;

    // ---- Accounting & Diagnostics -------------------------------------------

    [[nodiscard]] RenderTexturePoolStats Stats() const noexcept;
    [[nodiscard]] uint32_t CurrentDeviceEpoch() const noexcept { return m_deviceEpoch; }
    [[nodiscard]] bool IsPhysicalSlotReusable(PhysicalAllocationId allocId) const noexcept;
    [[nodiscard]] PhysicalSlotState GetPhysicalSlotState(PhysicalAllocationId allocId) const noexcept;
    // A frame may sample a persistent target without redrawing it. Include the final reader
    // in the same retirement frontier as the submission that produced the texture.
    [[nodiscard]] Result<void> RecordPublishedUse(uint64_t worldKey, LogicalTargetHandle handle,
                                                   SubmissionFenceToken useToken) noexcept;

private:
    struct PhysicalSlot {
        bool allocated = false;
        uint32_t slotIndex = 0u;
        PhysicalAllocationId allocId{};
        uint32_t deviceEpoch = 0u;
        RenderTextureDesc desc{};
        uint64_t byteSize = 0u;
        PhysicalSlotState state = PhysicalSlotState::Free;
        uint32_t activeLeaseCount = 0u;
        bool isTransient = false;
        FixedArray<SubmissionFenceToken, kMaxQueuesPerSlot> retireTokens{};
        uint32_t retireTokenCount = 0u;
        uint64_t lastUsedOrder = 0u;
    };

    struct LogicalSlot {
        bool occupied = false;
        bool retiredForever = false;
        uint32_t slotId = 0u; // 1-based
        uint32_t generation = 0u;
        uint64_t worldKey = 0u;
        RenderTextureDesc publishedDesc{};
        RenderTextureDesc candidateDesc{};
        uint64_t descRevision = 0u;
        uint64_t bindingSeq = 0u;
        uint64_t nextContentVersion = 1u;
        TargetVersionIdentity published{};
        TargetVersionIdentity candidate{};
        TargetVersionIdentity historyFront{};
        bool hasCandidate = false;
        uint64_t candidateFrameAttempt = 0u;
    };

    struct LeaseEntry {
        bool occupied = false;
        FrameLease lease{};
        uint32_t physicalSlotIdx = UINT32_MAX;
    };

    struct ReadbackTicket {
        bool occupied = false;
        ReadbackTicketState state = ReadbackTicketState::Empty;
        uint64_t requestSeq = 0u;
        uint64_t sessionId = 0u;
        uint64_t worldKey = 0u;
        uint64_t callerId = 0u;
        LogicalTargetHandle targetHandle{};
        uint64_t bindingSeq = 0u;
        uint64_t contentVersion = 0u;
        uint32_t deviceEpoch = 0u;
        uint64_t frameAttempt = 0u;
        uint64_t tickIndex = 0u;
        PixelSubRect region{};
        TargetFormat format = TargetFormat::RGBA8Unorm;
        TargetColorEncoding encoding = TargetColorEncoding::Linear;
        TargetAlphaMode alphaMode = TargetAlphaMode::Premultiplied;
        ReadbackFootprint footprint{};
        uint64_t leaseId = 0u;
        SubmissionFenceToken copyFenceToken{};
        const uint8_t* stagingSourceData = nullptr;
        size_t stagingSourceSize = 0u;
        bool stagingReserved = false;
        bool deliveryReserved = false;
    };

    [[nodiscard]] static bool CanRecordQueue(const PhysicalSlot& slot, uint32_t queueId) noexcept;
    TargetCommandReceipt CommitValidatedCandidate(LogicalSlot& logical, PhysicalSlot& physical,
                                                  SubmissionFenceToken submitToken,
                                                  const FenceCompletionState* fences) noexcept;
    [[nodiscard]] Result<LogicalSlot*> ResolveLogicalMutable(uint64_t worldKey, LogicalTargetHandle handle) noexcept;
    [[nodiscard]] Result<const LogicalSlot*> ResolveLogicalConst(uint64_t worldKey,
                                                                 LogicalTargetHandle handle) const noexcept;
    [[nodiscard]] PhysicalSlot* FindPhysicalById(PhysicalAllocationId allocId) noexcept;
    [[nodiscard]] const PhysicalSlot* FindPhysicalById(PhysicalAllocationId allocId) const noexcept;
    [[nodiscard]] Result<uint32_t> AllocateOrReusePhysicalSlot(const RenderTextureDesc& desc, bool isTransient,
                                                               PhysicalSlotState targetState,
                                                               const FenceCompletionState* fences,
                                                               uint64_t frameAttempt) noexcept;
    void RecordRetireToken(PhysicalSlot& slot, SubmissionFenceToken token) noexcept;
    [[nodiscard]] bool AreSlotFencesComplete(const PhysicalSlot& slot, const FenceCompletionState& fences) const noexcept;
    void TryTransitionRetiringSlot(PhysicalSlot& slot, const FenceCompletionState* fences) noexcept;
    void EvictLruIdleSlotsIfNeeded(uint64_t neededBytes) noexcept;
    void CancelReadbacksMatching(uint64_t worldKey, LogicalTargetHandle handle, uint64_t oldBindingSeqOnly,
                                 bool matchAllWorld, uint64_t callerIdFilter) noexcept;
    void ReleaseReadbackReservations(ReadbackTicket& ticket, bool releasePhysicalLease) noexcept;
    void RecordFirstError(ErrorCode code, uint64_t frameAttempt) noexcept;

    bool m_initialized = false;
    RenderTexturePoolConfig m_config{};
    TargetDeviceCapabilities m_caps{};
    uint32_t m_deviceEpoch = 1u;
    bool m_surfaceSuspended = false;
    bool m_injectNextAllocOom = false;

    uint64_t m_nextPhysicalAllocId = 1u;
    uint64_t m_nextLeaseId = 1u;
    uint64_t m_nextBindingSeq = 1u;
    uint64_t m_nextRequestSeq = 1u;
    uint64_t m_lruCounter = 1u;

    uint64_t m_residentBytes = 0u;
    uint64_t m_peakResidentBytes = 0u;
    uint64_t m_stagingBytesInUse = 0u;
    uint64_t m_peakStagingBytes = 0u;
    uint64_t m_pendingDeliveryBytes = 0u;
    uint32_t m_peakInFlightReadbacks = 0u;
    uint64_t m_poolHitCount = 0u;
    uint64_t m_poolMissCount = 0u;
    uint64_t m_rejectedAcquireCount = 0u;
    uint64_t m_canceledReadbackCount = 0u;
    uint64_t m_deliveredReadbackCount = 0u;
    ErrorCode m_firstError = ErrorCode::Ok;
    uint64_t m_firstErrorFrameAttempt = 0u;

    FixedArray<LogicalSlot, kMaxLogicalSlots> m_logicalSlots{};
    FixedArray<PhysicalSlot, kMaxPhysicalSlots> m_physicalSlots{};
    FixedArray<LeaseEntry, kMaxActiveLeases> m_leases{};
    FixedArray<ReadbackTicket, kMaxReadbackTickets> m_readbacks{};
};

} // namespace nova::presentation::targets
