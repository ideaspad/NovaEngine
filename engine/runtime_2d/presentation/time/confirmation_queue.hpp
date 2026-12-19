#pragma once

// P05 Script Step Staging, Dual-Page Confirmed Fact Queue, Zero-Delta Handoff & Fact Reconciliation.
// Implements time-events.md §3.1, §4.2, §5, §6 and particle-runtime.md §1, §2.
// Strictly STL-free (ADR-0012), bounded pre-allocated storage, zero hot-path heap allocations.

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
};

class ScriptStepStaging {
public:
    static constexpr size_t kMaxCapacity = 256u;

    ScriptStepStaging() noexcept = default;

    [[nodiscard]] Result<void> Configure(size_t maxPerStep) noexcept;
    void Clear() noexcept;

    [[nodiscard]] Result<void> Stage(const ScriptStagedVfxInput& input,
                                     QueueOverflowDetail* outOverflow = nullptr) noexcept;

    [[nodiscard]] size_t Count() const noexcept { return m_count; }
    [[nodiscard]] size_t Capacity() const noexcept { return m_limit; }
    [[nodiscard]] Span<const ScriptStagedVfxInput> Items() const noexcept {
        return Span<const ScriptStagedVfxInput>(m_items.Data(), m_count);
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

    [[nodiscard]] uint64_t ComputeTrajectoryDigest() const noexcept;
};

class FactConfirmationQueue {
public:
    static constexpr size_t kMaxRecordStorage = 512u;
    static constexpr size_t kMaxStepMarkerStorage = 32u;
    static constexpr size_t kMaxPayloadStorageBytes = 65536u;

    FactConfirmationQueue() noexcept = default;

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

enum class CorrectionDiffKind : uint8_t {
    Keep = 0u,
    Cancel = 1u,
    Replace = 2u,
    Create = 3u
};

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

} // namespace nova::presentation::time
