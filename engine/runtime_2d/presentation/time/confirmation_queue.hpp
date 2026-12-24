#pragma once

// P05 Script Step Staging, Dual-Page Confirmed Fact Queue, Zero-Delta Handoff & Fact Reconciliation.
// Implements time-events.md §3.1, §4.2, §5, §6 and particle-runtime.md §1, §2.
// Strictly STL-free (ADR-0012), bounded pre-allocated storage, zero hot-path heap allocations.

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "time_types.hpp"

namespace nova::presentation::time {

struct FactRecord {
    FactKey key{};
    uint16_t opCode = 0u;
    uint16_t flags = 0u;
    uint32_t payloadOffset = 0u; // Relative to queue payload buffer (internal) or consumer snapshot
    uint32_t payloadSize = 0u;
    uint64_t assetGuid = 0u;     // Non-zero for asset-referencing facts
    uint64_t requestId = 0u;
    uint64_t payloadDigest = 0u; // FNV-1a 64-bit over normalized payload bytes
};

struct ConfirmedStepMarker {
    uint64_t session = 0u;
    uint64_t worldKey = 0u;
    uint64_t tick = 0u;
    uint32_t recordCount = 0u;
    uint32_t payloadBytes = 0u;
    uint64_t stepDigest = 0u;
};

struct ConfirmationQueueConfig {
    uint64_t session = 1u;
    uint64_t worldKey = 1u;
    size_t maxScriptFactsPerStep = kDefaultScriptFactsPerStep;   // Default 64
    size_t recordCapacity = kDefaultConfirmedFactCapacity;        // Default 256 (4 * 64)
    size_t stepMarkerCapacity = kDefaultConfirmedStepMarkerCapacity;
    size_t payloadCapacityBytes = kDefaultPayloadCapacityBytes;
};

// ============================================================================
// Script Per-Step Staging Buffer (Bounded, Default 64 per Context per Step)
// ============================================================================

struct ScriptStagedVfxInput {
    FactKey key{};
    uint64_t assetGuid = 0u;
    float x = 0.0f;
    float y = 0.0f;
    float dirX = 1.0f;
    float dirY = 0.0f;
    float scale = 1.0f;
    uint32_t count = 1u;

    [[nodiscard]] bool HasValidParameters() const noexcept {
        return key.IsValid() && assetGuid != 0u && isfinite(x) && isfinite(y) && isfinite(dirX) && isfinite(dirY) &&
               isfinite(scale) && scale > 0.0f && count > 0u;
    }
};

class ScriptStepStaging {
public:
    static constexpr size_t kMaxCapacity = 256u;

    ScriptStepStaging() noexcept = default;
    ScriptStepStaging(const ScriptStepStaging&) = delete;
    ScriptStepStaging& operator=(const ScriptStepStaging&) = delete;
    ScriptStepStaging(ScriptStepStaging&&) = delete;
    ScriptStepStaging& operator=(ScriptStepStaging&&) = delete;

    [[nodiscard]] Result<void> Configure(size_t maxPerStep) noexcept;
    void Clear() noexcept;

    [[nodiscard]] Result<void> Stage(const ScriptStagedVfxInput& input,
                                     QueueOverflowDetail* outOverflow = nullptr) noexcept;

    [[nodiscard]] size_t Count() const noexcept { return m_count; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_limit; }
    [[nodiscard]] Span<const ScriptStagedVfxInput> Items() const noexcept {
        const size_t clampedCount = m_count <= kMaxCapacity ? m_count : kMaxCapacity;
        return Span<const ScriptStagedVfxInput>(m_items.Data(), clampedCount);
    }
    [[nodiscard]] bool HasFirstError() const noexcept { return !m_firstError.IsOk(); }
    [[nodiscard]] Error FirstError() const noexcept { return m_firstError; }
    [[nodiscard]] uint32_t FirstErrorOpIndex() const noexcept { return m_firstErrorOpIndex; }

private:
    FixedArray<ScriptStagedVfxInput, kMaxCapacity> m_items{};
    size_t m_limit = kDefaultScriptFactsPerStep;
    size_t m_count = 0u;
    uint32_t m_attemptedOps = 0u;
    Error m_firstError{};
    uint32_t m_firstErrorOpIndex = 0u;
};

// ============================================================================
// Confirmed Fact Ring/Dual-Page Queue with Atomic PostUpdate Commit & Rollback
// ============================================================================

// Zero-delta transfer sink: receives confirmed facts & step markers without calling user code or advancing time.
struct ZeroDeltaTransferBatch {
    static constexpr size_t kMaxRecords = 512u;
    static constexpr size_t kMaxSteps = 32u;
    static constexpr size_t kMaxPayloadBytes = 65536u;

    FixedArray<FactRecord, kMaxRecords> records{};
    size_t recordCount = 0u;
    FixedArray<ConfirmedStepMarker, kMaxSteps> steps{};
    size_t stepCount = 0u;
    FixedArray<uint8_t, kMaxPayloadBytes> payload{};
    size_t payloadBytes = 0u;

    void Clear() noexcept {
        recordCount = 0u;
        stepCount = 0u;
        payloadBytes = 0u;
    }

    [[nodiscard]] constexpr bool IsWithinBounds() const noexcept {
        return recordCount <= kMaxRecords && stepCount <= kMaxSteps && payloadBytes <= kMaxPayloadBytes;
    }

    [[nodiscard]] Span<const FactRecord> RecordsView() const noexcept {
        const size_t clamped = recordCount <= kMaxRecords ? recordCount : kMaxRecords;
        return Span<const FactRecord>(records.Data(), clamped);
    }

    [[nodiscard]] Span<const ConfirmedStepMarker> StepsView() const noexcept {
        const size_t clamped = stepCount <= kMaxSteps ? stepCount : kMaxSteps;
        return Span<const ConfirmedStepMarker>(steps.Data(), clamped);
    }

    [[nodiscard]] Span<const uint8_t> PayloadView() const noexcept {
        const size_t clamped = payloadBytes <= kMaxPayloadBytes ? payloadBytes : kMaxPayloadBytes;
        return Span<const uint8_t>(payload.Data(), clamped);
    }

    [[nodiscard]] uint64_t ComputeTrajectoryDigest() const noexcept;
};

class FactConfirmationQueue {
public:
    static constexpr size_t kMaxRecordStorage = 512u;
    static constexpr size_t kMaxStepMarkerStorage = 32u;
    static constexpr size_t kMaxPayloadStorageBytes = 65536u;

    FactConfirmationQueue() noexcept = default;
    FactConfirmationQueue(const FactConfirmationQueue&) = delete;
    FactConfirmationQueue& operator=(const FactConfirmationQueue&) = delete;
    FactConfirmationQueue(FactConfirmationQueue&&) = delete;
    FactConfirmationQueue& operator=(FactConfirmationQueue&&) = delete;

    [[nodiscard]] Result<void> Initialize(const ConfirmationQueueConfig& config) noexcept;
    void ResetForNewWorld(uint64_t newSession, uint64_t newWorldKey) noexcept;

    // Begin preparing a candidate fixed step (before First/FixedUpdate/PostUpdate writes).
    // Fails with OutOfCapacity if no step-end marker slot is free (caller should run ZeroDeltaTransfer first).
    [[nodiscard]] Result<void> PrepareStep(uint64_t attemptTick,
                                           QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Stage one fact + optional payload bytes into the active candidate step.
    // Validates session, worldKey, tick match, non-zero key, duplicate key within step, record capacity, and payload
    // byte capacity atomically BEFORE mutating any write cursor.
    [[nodiscard]] Result<void> StageFact(const FactRecord& fact, Span<const uint8_t> payload = {},
                                         QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Convenience: copy an entire validated ScriptStepStaging batch into the active candidate step.
    [[nodiscard]] Result<void> StageFromScriptBuffer(const ScriptStepStaging& staging, uint64_t attemptTick,
                                                     QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Infallible O(1) PostUpdate commit: seals step-end marker (even for empty steps) and advances confirmed high water.
    void CommitStep() noexcept;

    // Infallible O(1) rollback: discards ONLY the active candidate step, preserving all previously committed steps.
    void RollbackStep() noexcept;

    // Zero-delta handoff: moves all confirmed (unconsumed) records & step markers into outBatch without invoking
    // user callbacks or consuming visual/UI time, reclaiming confirmed queue capacity for subsequent fixed steps.
    [[nodiscard]] Result<size_t> ZeroDeltaTransfer(ZeroDeltaTransferBatch& outBatch,
                                                   QueueOverflowDetail* outOverflow = nullptr) noexcept;

    // Read-only peek of confirmed (committed, unconsumed) records and step markers in FIFO order.
    [[nodiscard]] size_t ConfirmedRecordCount() const noexcept { return m_confirmedRecords; }
    [[nodiscard]] size_t ConfirmedStepCount() const noexcept { return m_confirmedSteps; }
    [[nodiscard]] size_t ConfirmedPayloadBytes() const noexcept { return m_confirmedPayloadBytes; }
    [[nodiscard]] size_t CandidateRecordCount() const noexcept { return m_candidateRecords; }
    [[nodiscard]] size_t RecordCapacity() const noexcept { return m_recordCapacity; }
    [[nodiscard]] size_t StepMarkerCapacity() const noexcept { return m_stepCapacity; }
    [[nodiscard]] size_t PayloadCapacityBytes() const noexcept { return m_payloadCapacity; }
    [[nodiscard]] size_t PeakConfirmedRecords() const noexcept { return m_peakConfirmedRecords; }
    [[nodiscard]] uint64_t LastCommittedTick() const noexcept { return m_lastCommittedTick; }
    [[nodiscard]] bool HasActiveCandidate() const noexcept { return m_stepActive; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] uint64_t Session() const noexcept { return m_session; }
    [[nodiscard]] uint64_t WorldKey() const noexcept { return m_worldKey; }

    [[nodiscard]] bool TryPeekConfirmedRecord(size_t index, FactRecord& outRecord) const noexcept;
    [[nodiscard]] bool TryPeekConfirmedStep(size_t index, ConfirmedStepMarker& outMarker) const noexcept;
    [[nodiscard]] bool TryReadConfirmedPayload(const FactRecord& record, Span<uint8_t> outBytes) const noexcept;

    // Consume oldest confirmed step (advances consumer cursor and reclaims record + payload + marker slots).
    [[nodiscard]] Result<ConfirmedStepMarker> ConsumeOldestStep() noexcept;

private:
    uint64_t m_session = 0u;
    uint64_t m_worldKey = 0u;
    bool m_initialized = false;

    size_t m_recordCapacity = kDefaultConfirmedFactCapacity;
    size_t m_stepCapacity = kDefaultConfirmedStepMarkerCapacity;
    size_t m_payloadCapacity = kDefaultPayloadCapacityBytes;

    FixedArray<FactRecord, kMaxRecordStorage> m_records{};
    FixedArray<ConfirmedStepMarker, kMaxStepMarkerStorage> m_steps{};
    FixedArray<uint8_t, kMaxPayloadStorageBytes> m_payload{};

    // Ring cursors for confirmed (published, unconsumed) data.
    size_t m_recordReadHead = 0u;
    size_t m_confirmedRecords = 0u;
    size_t m_stepReadHead = 0u;
    size_t m_confirmedSteps = 0u;
    size_t m_payloadReadHead = 0u;
    size_t m_confirmedPayloadBytes = 0u;

    // Active candidate step region (appended immediately after confirmed tail; discarded on RollbackStep).
    bool m_stepActive = false;
    uint64_t m_activeAttemptTick = 0u;
    size_t m_candidateRecords = 0u;
    size_t m_candidatePayloadBytes = 0u;

    uint64_t m_lastCommittedTick = 0u;
    size_t m_peakConfirmedRecords = 0u;
};

// ============================================================================
// Fact Reconciliation & Bounded Correction Window (particle-runtime.md §2)
// ============================================================================

enum class ReconcileAction : uint8_t {
    Accepted = 0u,
    Deduplicated = 1u,
    DeduplicatedStale = 2u
};

[[nodiscard]] constexpr bool IsValidReconcileAction(ReconcileAction action) noexcept {
    return static_cast<uint8_t>(action) <= static_cast<uint8_t>(ReconcileAction::DeduplicatedStale);
}

enum class CorrectionDiffKind : uint8_t {
    Keep = 0u,
    Cancel = 1u,
    Replace = 2u,
    Create = 3u
};

[[nodiscard]] constexpr bool IsValidCorrectionDiffKind(CorrectionDiffKind kind) noexcept {
    return static_cast<uint8_t>(kind) <= static_cast<uint8_t>(CorrectionDiffKind::Create);
}

struct CorrectionDiff {
    FactKey key{};
    CorrectionDiffKind kind = CorrectionDiffKind::Keep;
    uint64_t oldDigest = 0u;
    uint64_t newDigest = 0u;
    bool notificationSuppressed = false; // True when already dispatched -> must NOT re-emit
};

class FactReconciler {
public:
    static constexpr size_t kMaxWindowRecords = kDefaultCorrectionWindowRecordCapacity;

    FactReconciler() noexcept = default;
    FactReconciler(const FactReconciler&) = delete;
    FactReconciler& operator=(const FactReconciler&) = delete;
    FactReconciler(FactReconciler&&) = delete;
    FactReconciler& operator=(FactReconciler&&) = delete;

    [[nodiscard]] Result<void> Initialize(uint64_t session, uint64_t worldKey,
                                          uint64_t correctionWindowTicks = kDefaultCorrectionWindowTicks,
                                          size_t maxRecords = kMaxWindowRecords) noexcept;
    void ResetForNewWorld(uint64_t newSession, uint64_t newWorldKey) noexcept;

    // Normal delivery: deduplicates redelivered facts <= acceptedTickHighWater; rejects tick gaps and digest conflicts.
    [[nodiscard]] Result<ReconcileAction> AcceptNormalFact(const FactRecord& fact) noexcept;

    // Advance continuous accepted step high-water (requires monotonic tick == acceptedTickHighWater + 1).
    [[nodiscard]] Result<void> AdvanceStepEnd(uint64_t tick) noexcept;

    // Mark a fact as having already dispatched external notifications (suppresses re-emission on correction/replay).
    [[nodiscard]] bool MarkNotificationDispatched(const FactKey& key) noexcept;
    [[nodiscard]] bool IsNotificationDispatched(const FactKey& key) const noexcept;

    // Explicit correction batch over [startTick, endTick] inside window W.
    // Out-of-window startTick returns InvalidArgument (caller must rebuild from checkpoint).
    [[nodiscard]] Result<void> ApplyCorrectionBatch(uint64_t startTick, uint64_t endTick,
                                                    Span<const FactRecord> correctedFacts,
                                                    Span<CorrectionDiff> outDiffs, size_t& outDiffCount) noexcept;

    [[nodiscard]] uint64_t AcceptedTickHighWater() const noexcept { return m_acceptedTickHighWater; }
    [[nodiscard]] bool HasAcceptedAnyTick() const noexcept { return m_hasAcceptedAnyTick; }
    [[nodiscard]] bool IsInitialized() const noexcept { return m_initialized; }
    [[nodiscard]] uint64_t CorrectionWindowTicks() const noexcept { return m_windowTicks; }
    [[nodiscard]] size_t RetainedCount() const noexcept { return m_entryCount; }
    [[nodiscard]] uint64_t DeduplicatedCount() const noexcept { return m_deduplicatedCount; }

private:
    struct WindowEntry {
        FactKey key{};
        uint64_t payloadDigest = 0u;
        bool dispatched = false;
        bool active = false;
    };

    void PruneExpiredEntries() noexcept;
    [[nodiscard]] WindowEntry* FindEntry(const FactKey& key) noexcept;
    [[nodiscard]] const WindowEntry* FindEntry(const FactKey& key) const noexcept;

    uint64_t m_session = 0u;
    uint64_t m_worldKey = 0u;
    bool m_initialized = false;
    uint64_t m_windowTicks = kDefaultCorrectionWindowTicks;
    size_t m_maxEntries = kMaxWindowRecords;
    uint64_t m_acceptedTickHighWater = 0u;
    bool m_hasAcceptedAnyTick = false;
    uint64_t m_deduplicatedCount = 0u;

    FixedArray<WindowEntry, kMaxWindowRecords> m_entries{};
    size_t m_entryCount = 0u;
};

[[nodiscard]] constexpr bool IsValidConfirmationQueueConfig(const ConfirmationQueueConfig& config) noexcept {
    return config.session != 0u && config.worldKey != 0u && config.maxScriptFactsPerStep > 0u &&
           config.maxScriptFactsPerStep <= ScriptStepStaging::kMaxCapacity && config.recordCapacity > 0u &&
           config.recordCapacity <= FactConfirmationQueue::kMaxRecordStorage && config.stepMarkerCapacity > 0u &&
           config.stepMarkerCapacity <= FactConfirmationQueue::kMaxStepMarkerStorage &&
           config.payloadCapacityBytes <= FactConfirmationQueue::kMaxPayloadStorageBytes;
}

// ============================================================================
// ABI, Layout, Capacity & Ownership Compile-Time Invariants
// ============================================================================

static_assert(sizeof(ReconcileAction) == 1u && std::is_same_v<std::underlying_type_t<ReconcileAction>, uint8_t>,
              "ReconcileAction ABI width invariant");
static_assert(static_cast<uint8_t>(ReconcileAction::Accepted) == 0u &&
                  static_cast<uint8_t>(ReconcileAction::Deduplicated) == 1u &&
                  static_cast<uint8_t>(ReconcileAction::DeduplicatedStale) == 2u,
              "ReconcileAction enumerator value invariant");
static_assert(IsValidReconcileAction(ReconcileAction::Accepted) &&
                  IsValidReconcileAction(ReconcileAction::DeduplicatedStale) &&
                  !IsValidReconcileAction(static_cast<ReconcileAction>(3u)),
              "ReconcileAction validation invariant");

static_assert(sizeof(CorrectionDiffKind) == 1u && std::is_same_v<std::underlying_type_t<CorrectionDiffKind>, uint8_t>,
              "CorrectionDiffKind ABI width invariant");
static_assert(static_cast<uint8_t>(CorrectionDiffKind::Keep) == 0u &&
                  static_cast<uint8_t>(CorrectionDiffKind::Cancel) == 1u &&
                  static_cast<uint8_t>(CorrectionDiffKind::Replace) == 2u &&
                  static_cast<uint8_t>(CorrectionDiffKind::Create) == 3u,
              "CorrectionDiffKind enumerator value invariant");
static_assert(IsValidCorrectionDiffKind(CorrectionDiffKind::Keep) &&
                  IsValidCorrectionDiffKind(CorrectionDiffKind::Create) &&
                  !IsValidCorrectionDiffKind(static_cast<CorrectionDiffKind>(4u)),
              "CorrectionDiffKind validation invariant");

static_assert(std::is_trivially_copyable_v<FactRecord> && std::is_standard_layout_v<FactRecord> &&
                  std::is_aggregate_v<FactRecord>,
              "FactRecord value-type invariant");
static_assert(sizeof(FactRecord) == 88u && alignof(FactRecord) == 8u && offsetof(FactRecord, key) == 0u &&
                  offsetof(FactRecord, opCode) == 48u && offsetof(FactRecord, flags) == 50u &&
                  offsetof(FactRecord, payloadOffset) == 52u && offsetof(FactRecord, payloadSize) == 56u &&
                  offsetof(FactRecord, assetGuid) == 64u && offsetof(FactRecord, requestId) == 72u &&
                  offsetof(FactRecord, payloadDigest) == 80u,
              "FactRecord ABI layout invariant");

static_assert(std::is_trivially_copyable_v<ConfirmedStepMarker> && std::is_standard_layout_v<ConfirmedStepMarker> &&
                  std::is_aggregate_v<ConfirmedStepMarker>,
              "ConfirmedStepMarker value-type invariant");
static_assert(sizeof(ConfirmedStepMarker) == 40u && alignof(ConfirmedStepMarker) == 8u &&
                  offsetof(ConfirmedStepMarker, session) == 0u && offsetof(ConfirmedStepMarker, worldKey) == 8u &&
                  offsetof(ConfirmedStepMarker, tick) == 16u && offsetof(ConfirmedStepMarker, recordCount) == 24u &&
                  offsetof(ConfirmedStepMarker, payloadBytes) == 28u &&
                  offsetof(ConfirmedStepMarker, stepDigest) == 32u,
              "ConfirmedStepMarker ABI layout invariant");

static_assert(std::is_trivially_copyable_v<ConfirmationQueueConfig> &&
                  std::is_standard_layout_v<ConfirmationQueueConfig> && std::is_aggregate_v<ConfirmationQueueConfig>,
              "ConfirmationQueueConfig value-type invariant");
static_assert(IsValidConfirmationQueueConfig(ConfirmationQueueConfig{}) &&
                  !IsValidConfirmationQueueConfig(ConfirmationQueueConfig{0u, 1u, 64u, 256u, 16u, 32768u}) &&
                  !IsValidConfirmationQueueConfig(ConfirmationQueueConfig{1u, 0u, 64u, 256u, 16u, 32768u}) &&
                  !IsValidConfirmationQueueConfig(
                      ConfirmationQueueConfig{1u, 1u, 64u, FactConfirmationQueue::kMaxRecordStorage + 1u, 16u, 32768u}),
              "ConfirmationQueueConfig validation invariant");

static_assert(std::is_trivially_copyable_v<ScriptStagedVfxInput> &&
                  std::is_standard_layout_v<ScriptStagedVfxInput> && std::is_aggregate_v<ScriptStagedVfxInput>,
              "ScriptStagedVfxInput value-type invariant");
static_assert(sizeof(ScriptStagedVfxInput) == 80u && alignof(ScriptStagedVfxInput) == 8u &&
                  offsetof(ScriptStagedVfxInput, key) == 0u && offsetof(ScriptStagedVfxInput, assetGuid) == 48u &&
                  offsetof(ScriptStagedVfxInput, x) == 56u && offsetof(ScriptStagedVfxInput, scale) == 72u &&
                  offsetof(ScriptStagedVfxInput, count) == 76u,
              "ScriptStagedVfxInput ABI layout invariant");

static_assert(std::is_trivially_copyable_v<ZeroDeltaTransferBatch> &&
                  std::is_standard_layout_v<ZeroDeltaTransferBatch> && std::is_aggregate_v<ZeroDeltaTransferBatch>,
              "ZeroDeltaTransferBatch value-type invariant");

static_assert(std::is_trivially_copyable_v<CorrectionDiff> && std::is_standard_layout_v<CorrectionDiff> &&
                  std::is_aggregate_v<CorrectionDiff>,
              "CorrectionDiff value-type invariant");
static_assert(sizeof(CorrectionDiff) == 80u && alignof(CorrectionDiff) == 8u && offsetof(CorrectionDiff, key) == 0u &&
                  offsetof(CorrectionDiff, kind) == 48u && offsetof(CorrectionDiff, oldDigest) == 56u &&
                  offsetof(CorrectionDiff, newDigest) == 64u &&
                  offsetof(CorrectionDiff, notificationSuppressed) == 72u,
              "CorrectionDiff ABI layout invariant");

static_assert(kDefaultScriptFactsPerStep <= ScriptStepStaging::kMaxCapacity &&
                  kDefaultConfirmedFactCapacity <= FactConfirmationQueue::kMaxRecordStorage &&
                  kDefaultConfirmedStepMarkerCapacity <= FactConfirmationQueue::kMaxStepMarkerStorage &&
                  kDefaultPayloadCapacityBytes <= FactConfirmationQueue::kMaxPayloadStorageBytes &&
                  FactConfirmationQueue::kMaxRecordStorage <= ZeroDeltaTransferBatch::kMaxRecords &&
                  FactConfirmationQueue::kMaxStepMarkerStorage <= ZeroDeltaTransferBatch::kMaxSteps &&
                  FactConfirmationQueue::kMaxPayloadStorageBytes <= ZeroDeltaTransferBatch::kMaxPayloadBytes,
              "Confirmation queue capacity hierarchy invariant");

static_assert(!std::is_copy_constructible_v<ScriptStepStaging> && !std::is_copy_assignable_v<ScriptStepStaging> &&
                  !std::is_move_constructible_v<ScriptStepStaging> && !std::is_move_assignable_v<ScriptStepStaging> &&
                  std::is_nothrow_default_constructible_v<ScriptStepStaging> &&
                  std::is_nothrow_destructible_v<ScriptStepStaging>,
              "ScriptStepStaging ownership & lifetime invariant");
static_assert(!std::is_copy_constructible_v<FactConfirmationQueue> &&
                  !std::is_copy_assignable_v<FactConfirmationQueue> &&
                  !std::is_move_constructible_v<FactConfirmationQueue> &&
                  !std::is_move_assignable_v<FactConfirmationQueue> &&
                  std::is_nothrow_default_constructible_v<FactConfirmationQueue> &&
                  std::is_nothrow_destructible_v<FactConfirmationQueue>,
              "FactConfirmationQueue ownership & lifetime invariant");
static_assert(!std::is_copy_constructible_v<FactReconciler> && !std::is_copy_assignable_v<FactReconciler> &&
                  !std::is_move_constructible_v<FactReconciler> && !std::is_move_assignable_v<FactReconciler> &&
                  std::is_nothrow_default_constructible_v<FactReconciler> &&
                  std::is_nothrow_destructible_v<FactReconciler>,
              "FactReconciler ownership & lifetime invariant");

} // namespace nova::presentation::time
