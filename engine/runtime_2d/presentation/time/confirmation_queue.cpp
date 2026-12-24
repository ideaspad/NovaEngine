#include "confirmation_queue.hpp"

namespace nova::presentation::time {

namespace {

[[nodiscard]] uint64_t HashU64(uint64_t h, uint64_t v) noexcept {
    for (uint32_t i = 0u; i < 8u; ++i) {
        h ^= static_cast<uint64_t>((v >> (i * 8u)) & UINT64_C(0xFF));
        h *= kFnvPrime64;
    }
    return h;
}

[[nodiscard]] uint64_t HashBytes(Span<const uint8_t> bytes) noexcept {
    return Fnv1a64(bytes.Data(), bytes.Size());
}

[[nodiscard]] uint64_t HashStagedVfxInput(const ScriptStagedVfxInput& in) noexcept {
    uint64_t h = kFnvOffsetBasis64;
    h = HashU64(h, in.key.Digest());
    h = HashU64(h, in.assetGuid);
    auto mixF32 = [&h](float f) noexcept {
        if (f == 0.0f) {
            f = 0.0f; // Canonicalize -0.0f -> +0.0f for deterministic hashing
        }
        uint32_t bits = 0u;
        memcpy(&bits, &f, sizeof(bits));
        h = HashU64(h, static_cast<uint64_t>(bits));
    };
    mixF32(in.x);
    mixF32(in.y);
    mixF32(in.dirX);
    mixF32(in.dirY);
    mixF32(in.scale);
    h = HashU64(h, static_cast<uint64_t>(in.count));
    return h;
}

} // namespace

// ============================================================================
// ScriptStepStaging
// ============================================================================

Result<void> ScriptStepStaging::Configure(size_t maxPerStep) noexcept {
    if (maxPerStep == 0u || maxPerStep > kMaxCapacity) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid script staging capacity");
    }
    m_limit = maxPerStep;
    Clear();
    return Result<void>::Success();
}

void ScriptStepStaging::Clear() noexcept {
    m_count = 0u;
    m_attemptedOps = 0u;
    m_firstError = {};
    m_firstErrorOpIndex = 0u;
}

Result<void> ScriptStepStaging::Stage(const ScriptStagedVfxInput& input,
                                      QueueOverflowDetail* outOverflow) noexcept {
    if (m_attemptedOps < UINT32_MAX) {
        ++m_attemptedOps;
    }
    const uint32_t opIndex = m_attemptedOps;

    auto recordFirstErr = [this, opIndex](Error err) noexcept -> Result<void> {
        if (m_firstError.IsOk()) {
            m_firstError = err;
            m_firstErrorOpIndex = opIndex;
        }
        return err;
    };

    if (!input.key.IsValid() || input.assetGuid == 0u) {
        return recordFirstErr(MakeTimeError(ErrorCode::InvalidArgument, "zero key or assetGuid", opIndex));
    }
    if (!isfinite(input.x) || !isfinite(input.y) || !isfinite(input.dirX) || !isfinite(input.dirY) ||
        !isfinite(input.scale) || input.scale <= 0.0f || input.count == 0u) {
        return recordFirstErr(MakeTimeError(ErrorCode::InvalidArgument, "invalid staged VFX parameters", opIndex));
    }
    for (size_t i = 0u; i < m_count; ++i) {
        if (m_items[i].key == input.key) {
            return recordFirstErr(MakeTimeError(ErrorCode::DuplicateKey, "duplicate FactKey in script batch", opIndex));
        }
    }
    if (!CheckQueueCapacity(m_limit, m_count, 0u, 1u)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ScriptStaging;
            outOverflow->requiredCount = 1u;
            outOverflow->availableCount = AvailableQueueCapacity(m_limit, m_count, 0u);
            outOverflow->firstFailingKey = input.key;
            outOverflow->firstFailingOpIndex = opIndex;
        }
        return recordFirstErr(
            MakeTimeError(ErrorCode::OutOfCapacity, "script per-step VFX staging full", opIndex));
    }
    m_items[m_count++] = input;
    return Result<void>::Success();
}

// ============================================================================
// ZeroDeltaTransferBatch
// ============================================================================

uint64_t ZeroDeltaTransferBatch::ComputeTrajectoryDigest() const noexcept {
    const size_t clampedSteps = stepCount <= kMaxSteps ? stepCount : kMaxSteps;
    const size_t clampedRecords = recordCount <= kMaxRecords ? recordCount : kMaxRecords;
    uint64_t h = kFnvOffsetBasis64;
    h = HashU64(h, static_cast<uint64_t>(clampedSteps));
    for (size_t i = 0u; i < clampedSteps; ++i) {
        h = HashU64(h, steps[i].session);
        h = HashU64(h, steps[i].worldKey);
        h = HashU64(h, steps[i].tick);
        h = HashU64(h, static_cast<uint64_t>(steps[i].recordCount));
        h = HashU64(h, steps[i].stepDigest);
    }
    h = HashU64(h, static_cast<uint64_t>(clampedRecords));
    for (size_t i = 0u; i < clampedRecords; ++i) {
        h = HashU64(h, records[i].key.Digest());
        h = HashU64(h, records[i].assetGuid);
        h = HashU64(h, records[i].requestId);
        h = HashU64(h, records[i].payloadDigest);
    }
    return h;
}

// ============================================================================
// FactConfirmationQueue
// ============================================================================

Result<void> FactConfirmationQueue::Initialize(const ConfirmationQueueConfig& config) noexcept {
    if (config.session == 0u || config.worldKey == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "session and worldKey must be non-zero");
    }
    if (config.recordCapacity == 0u || config.recordCapacity > kMaxRecordStorage) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid confirmed record capacity");
    }
    if (config.stepMarkerCapacity == 0u || config.stepMarkerCapacity > kMaxStepMarkerStorage) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid confirmed step marker capacity");
    }
    if (config.payloadCapacityBytes > kMaxPayloadStorageBytes) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid confirmed payload capacity");
    }

    m_session = config.session;
    m_worldKey = config.worldKey;
    m_recordCapacity = config.recordCapacity;
    m_stepCapacity = config.stepMarkerCapacity;
    m_payloadCapacity = config.payloadCapacityBytes;
    m_initialized = true;

    m_recordReadHead = 0u;
    m_confirmedRecords = 0u;
    m_stepReadHead = 0u;
    m_confirmedSteps = 0u;
    m_payloadReadHead = 0u;
    m_confirmedPayloadBytes = 0u;
    m_stepActive = false;
    m_activeAttemptTick = 0u;
    m_candidateRecords = 0u;
    m_candidatePayloadBytes = 0u;
    m_lastCommittedTick = 0u;
    m_peakConfirmedRecords = 0u;
    return Result<void>::Success();
}

void FactConfirmationQueue::ResetForNewWorld(uint64_t newSession, uint64_t newWorldKey) noexcept {
    m_session = newSession;
    m_worldKey = newWorldKey;
    if (newSession == 0u || newWorldKey == 0u) {
        m_initialized = false;
    }
    m_recordReadHead = 0u;
    m_confirmedRecords = 0u;
    m_stepReadHead = 0u;
    m_confirmedSteps = 0u;
    m_payloadReadHead = 0u;
    m_confirmedPayloadBytes = 0u;
    m_stepActive = false;
    m_activeAttemptTick = 0u;
    m_candidateRecords = 0u;
    m_candidatePayloadBytes = 0u;
    m_lastCommittedTick = 0u;
}

Result<void> FactConfirmationQueue::PrepareStep(uint64_t attemptTick, QueueOverflowDetail* outOverflow) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "FactConfirmationQueue not initialized");
    }
    if (m_stepActive) {
        return MakeTimeError(ErrorCode::InvalidState, "candidate step already active");
    }
    if (attemptTick == 0u || attemptTick <= m_lastCommittedTick) {
        return MakeTimeError(ErrorCode::InvalidArgument, "attemptTick must strictly increase");
    }
    if (!CheckQueueCapacity(m_stepCapacity, m_confirmedSteps, 0u, 1u)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedStepMarkers;
            outOverflow->requiredCount = 1u;
            outOverflow->availableCount = AvailableQueueCapacity(m_stepCapacity, m_confirmedSteps, 0u);
            outOverflow->firstFailingKey = {};
            outOverflow->firstFailingOpIndex = 0u;
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "confirmed step marker queue full; run ZeroDeltaTransfer");
    }
    m_stepActive = true;
    m_activeAttemptTick = attemptTick;
    m_candidateRecords = 0u;
    m_candidatePayloadBytes = 0u;
    return Result<void>::Success();
}

Result<void> FactConfirmationQueue::StageFact(const FactRecord& fact, Span<const uint8_t> payload,
                                              QueueOverflowDetail* outOverflow) noexcept {
    if (!m_initialized || !m_stepActive) {
        return MakeTimeError(ErrorCode::InvalidState, "no active candidate step");
    }
    if (!fact.key.IsValid() || fact.key.tick == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid FactKey or zero tick");
    }
    if (fact.key.session != m_session || fact.key.worldKey != m_worldKey) {
        return MakeTimeError(ErrorCode::CrossContext, "fact session or worldKey mismatch");
    }
    if (fact.key.tick != m_activeAttemptTick) {
        return MakeTimeError(ErrorCode::InvalidArgument, "fact tick does not match active step");
    }

    // Duplicate key detection inside the current candidate step (time-events.md §3.1).
    for (size_t i = 0u; i < m_candidateRecords; ++i) {
        const size_t idx = (m_recordReadHead + m_confirmedRecords + i) % m_recordCapacity;
        if (m_records[idx].key == fact.key) {
            return MakeTimeError(ErrorCode::DuplicateKey, "duplicate FactKey within candidate step");
        }
    }

    // Check BOTH record capacity AND payload byte capacity BEFORE mutating either.
    if (!CheckQueueCapacity(m_recordCapacity, m_confirmedRecords, m_candidateRecords, 1u)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedFacts;
            outOverflow->requiredCount = 1u;
            outOverflow->availableCount =
                AvailableQueueCapacity(m_recordCapacity, m_confirmedRecords, m_candidateRecords);
            outOverflow->firstFailingKey = fact.key;
            outOverflow->firstFailingOpIndex = static_cast<uint32_t>(m_candidateRecords + 1u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "confirmed fact queue full");
    }

    const size_t payloadBytes = payload.Size();
    if (payloadBytes > UINT32_MAX ||
        !CheckQueueCapacity(m_payloadCapacity, m_confirmedPayloadBytes, m_candidatePayloadBytes, payloadBytes)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedPayload;
            outOverflow->requiredCount = payloadBytes;
            outOverflow->availableCount =
                AvailableQueueCapacity(m_payloadCapacity, m_confirmedPayloadBytes, m_candidatePayloadBytes);
            outOverflow->firstFailingKey = fact.key;
            outOverflow->firstFailingOpIndex = static_cast<uint32_t>(m_candidateRecords + 1u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "confirmed payload buffer full");
    }

    // Write payload bytes into ring buffer.
    const size_t payloadWriteOffset =
        m_payloadCapacity > 0u ? ((m_payloadReadHead + m_confirmedPayloadBytes + m_candidatePayloadBytes) %
                                  m_payloadCapacity)
                               : 0u;
    if (payloadBytes > 0u) {
        const size_t firstChunk = payloadBytes < (m_payloadCapacity - payloadWriteOffset)
                                      ? payloadBytes
                                      : (m_payloadCapacity - payloadWriteOffset);
        memcpy(m_payload.Data() + payloadWriteOffset, payload.Data(), firstChunk);
        if (payloadBytes > firstChunk) {
            memcpy(m_payload.Data(), payload.Data() + firstChunk, payloadBytes - firstChunk);
        }
    }

    // Write record into ring buffer.
    FactRecord stored = fact;
    stored.payloadOffset = static_cast<uint32_t>(payloadWriteOffset);
    stored.payloadSize = static_cast<uint32_t>(payloadBytes);
    if (stored.payloadDigest == 0u && payloadBytes > 0u) {
        stored.payloadDigest = HashBytes(payload);
    }

    const size_t recordWriteIdx = (m_recordReadHead + m_confirmedRecords + m_candidateRecords) % m_recordCapacity;
    m_records[recordWriteIdx] = stored;
    ++m_candidateRecords;
    m_candidatePayloadBytes += payloadBytes;
    return Result<void>::Success();
}

Result<void> FactConfirmationQueue::StageFromScriptBuffer(const ScriptStepStaging& staging, uint64_t attemptTick,
                                                          QueueOverflowDetail* outOverflow) noexcept {
    if (!m_initialized || !m_stepActive || attemptTick != m_activeAttemptTick) {
        return MakeTimeError(ErrorCode::InvalidState, "candidate step not prepared for attemptTick");
    }
    if (staging.HasFirstError()) {
        return staging.FirstError();
    }
    const Span<const ScriptStagedVfxInput> items = staging.Items();
    // Preflight total record capacity before writing any item from the script buffer.
    if (!CheckQueueCapacity(m_recordCapacity, m_confirmedRecords, m_candidateRecords, items.Size())) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedFacts;
            outOverflow->requiredCount = items.Size();
            outOverflow->availableCount =
                AvailableQueueCapacity(m_recordCapacity, m_confirmedRecords, m_candidateRecords);
            if (!items.IsEmpty()) {
                outOverflow->firstFailingKey = items[0u].key;
            }
            outOverflow->firstFailingOpIndex = 1u;
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "confirmed fact queue cannot fit script step batch");
    }
    const size_t savedCandidateRecords = m_candidateRecords;
    const size_t savedCandidatePayloadBytes = m_candidatePayloadBytes;
    for (size_t i = 0u; i < items.Size(); ++i) {
        const ScriptStagedVfxInput& in = items[i];
        FactRecord rec{};
        rec.key = in.key;
        rec.opCode = 1u;
        rec.assetGuid = in.assetGuid;
        if (attemptTick <= (UINT64_MAX >> 16u)) {
            rec.requestId = (attemptTick << 16u) | static_cast<uint64_t>(i + 1u);
        } else {
            uint64_t reqHash = kFnvOffsetBasis64;
            reqHash = HashU64(reqHash, attemptTick);
            reqHash = HashU64(reqHash, static_cast<uint64_t>(i + 1u));
            rec.requestId = reqHash != 0u ? reqHash : UINT64_C(1);
        }
        rec.payloadDigest = HashStagedVfxInput(in);
        const Result<void> st = StageFact(rec, {}, outOverflow);
        if (st.IsErr()) {
            m_candidateRecords = savedCandidateRecords;
            m_candidatePayloadBytes = savedCandidatePayloadBytes;
            return st;
        }
    }
    return Result<void>::Success();
}

void FactConfirmationQueue::CommitStep() noexcept {
    if (!m_stepActive) {
        return;
    }
    // Compute deterministic digest over this step's records.
    uint64_t stepHash = kFnvOffsetBasis64;
    stepHash = HashU64(stepHash, m_session);
    stepHash = HashU64(stepHash, m_worldKey);
    stepHash = HashU64(stepHash, m_activeAttemptTick);
    stepHash = HashU64(stepHash, static_cast<uint64_t>(m_candidateRecords));
    for (size_t i = 0u; i < m_candidateRecords; ++i) {
        const size_t idx = (m_recordReadHead + m_confirmedRecords + i) % m_recordCapacity;
        stepHash = HashU64(stepHash, m_records[idx].key.Digest());
        stepHash = HashU64(stepHash, m_records[idx].payloadDigest);
    }

    // Seal step-end marker (even when m_candidateRecords == 0).
    ConfirmedStepMarker marker{};
    marker.session = m_session;
    marker.worldKey = m_worldKey;
    marker.tick = m_activeAttemptTick;
    marker.recordCount = static_cast<uint32_t>(m_candidateRecords);
    marker.payloadBytes = static_cast<uint32_t>(m_candidatePayloadBytes);
    marker.stepDigest = stepHash;

    const size_t markerIdx = (m_stepReadHead + m_confirmedSteps) % m_stepCapacity;
    m_steps[markerIdx] = marker;

    m_confirmedRecords += m_candidateRecords;
    m_confirmedPayloadBytes += m_candidatePayloadBytes;
    ++m_confirmedSteps;
    m_lastCommittedTick = m_activeAttemptTick;
    if (m_confirmedRecords > m_peakConfirmedRecords) {
        m_peakConfirmedRecords = m_confirmedRecords;
    }

    m_stepActive = false;
    m_activeAttemptTick = 0u;
    m_candidateRecords = 0u;
    m_candidatePayloadBytes = 0u;
}

void FactConfirmationQueue::RollbackStep() noexcept {
    // Discard ONLY the active candidate step; confirmed prefix cursors stay untouched.
    m_stepActive = false;
    m_activeAttemptTick = 0u;
    m_candidateRecords = 0u;
    m_candidatePayloadBytes = 0u;
}

bool FactConfirmationQueue::TryPeekConfirmedRecord(size_t index, FactRecord& outRecord) const noexcept {
    if (!m_initialized || index >= m_confirmedRecords) {
        return false;
    }
    const size_t idx = (m_recordReadHead + index) % m_recordCapacity;
    outRecord = m_records[idx];
    return true;
}

bool FactConfirmationQueue::TryPeekConfirmedStep(size_t index, ConfirmedStepMarker& outMarker) const noexcept {
    if (!m_initialized || index >= m_confirmedSteps) {
        return false;
    }
    const size_t idx = (m_stepReadHead + index) % m_stepCapacity;
    outMarker = m_steps[idx];
    return true;
}

bool FactConfirmationQueue::TryReadConfirmedPayload(const FactRecord& record, Span<uint8_t> outBytes) const noexcept {
    if (!m_initialized || record.payloadSize > outBytes.Size()) {
        return false;
    }
    if (record.payloadSize == 0u) {
        return true;
    }
    if (m_payloadCapacity == 0u || record.payloadSize > m_confirmedPayloadBytes ||
        record.payloadOffset >= m_payloadCapacity) {
        return false;
    }
    const size_t relOffset = record.payloadOffset >= m_payloadReadHead
                                 ? (record.payloadOffset - m_payloadReadHead)
                                 : (m_payloadCapacity - m_payloadReadHead + record.payloadOffset);
    if (relOffset > m_confirmedPayloadBytes || record.payloadSize > m_confirmedPayloadBytes - relOffset) {
        return false;
    }
    const size_t firstChunk = record.payloadSize < (m_payloadCapacity - record.payloadOffset)
                                  ? record.payloadSize
                                  : (m_payloadCapacity - record.payloadOffset);
    memcpy(outBytes.Data(), m_payload.Data() + record.payloadOffset, firstChunk);
    if (record.payloadSize > firstChunk) {
        memcpy(outBytes.Data() + firstChunk, m_payload.Data(), record.payloadSize - firstChunk);
    }
    return true;
}

Result<ConfirmedStepMarker> FactConfirmationQueue::ConsumeOldestStep() noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "FactConfirmationQueue not initialized");
    }
    if (m_confirmedSteps == 0u) {
        return MakeTimeError(ErrorCode::NotFound, "no confirmed steps pending");
    }
    const ConfirmedStepMarker marker = m_steps[m_stepReadHead];
    m_stepReadHead = (m_stepReadHead + 1u) % m_stepCapacity;
    --m_confirmedSteps;

    m_recordReadHead = (m_recordReadHead + marker.recordCount) % m_recordCapacity;
    m_confirmedRecords -= marker.recordCount;

    if (m_payloadCapacity > 0u) {
        m_payloadReadHead = (m_payloadReadHead + marker.payloadBytes) % m_payloadCapacity;
    }
    m_confirmedPayloadBytes -= marker.payloadBytes;
    return Result<ConfirmedStepMarker>::Success(marker);
}

Result<size_t> FactConfirmationQueue::ZeroDeltaTransfer(ZeroDeltaTransferBatch& outBatch,
                                                        QueueOverflowDetail* outOverflow) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "FactConfirmationQueue not initialized");
    }
    if (m_stepActive) {
        return MakeTimeError(ErrorCode::InvalidState, "cannot run ZeroDeltaTransfer during active candidate step");
    }
    // Preflight sink capacity BEFORE draining any confirmed data (atomic transfer).
    if (!CheckQueueCapacity(ZeroDeltaTransferBatch::kMaxSteps, outBatch.stepCount, 0u, m_confirmedSteps)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedStepMarkers;
            outOverflow->requiredCount = m_confirmedSteps;
            outOverflow->availableCount =
                AvailableQueueCapacity(ZeroDeltaTransferBatch::kMaxSteps, outBatch.stepCount, 0u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "transfer batch step capacity exceeded");
    }
    if (!CheckQueueCapacity(ZeroDeltaTransferBatch::kMaxRecords, outBatch.recordCount, 0u, m_confirmedRecords)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedFacts;
            outOverflow->requiredCount = m_confirmedRecords;
            outOverflow->availableCount =
                AvailableQueueCapacity(ZeroDeltaTransferBatch::kMaxRecords, outBatch.recordCount, 0u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "transfer batch record capacity exceeded");
    }
    if (!CheckQueueCapacity(ZeroDeltaTransferBatch::kMaxPayloadBytes, outBatch.payloadBytes, 0u,
                            m_confirmedPayloadBytes)) {
        if (outOverflow != nullptr) {
            outOverflow->queueId = QueueId::ConfirmedPayload;
            outOverflow->requiredCount = m_confirmedPayloadBytes;
            outOverflow->availableCount =
                AvailableQueueCapacity(ZeroDeltaTransferBatch::kMaxPayloadBytes, outBatch.payloadBytes, 0u);
        }
        return MakeTimeError(ErrorCode::OutOfCapacity, "transfer batch payload capacity exceeded");
    }

    const size_t transferredRecords = m_confirmedRecords;
    for (size_t i = 0u; i < m_confirmedRecords; ++i) {
        const size_t srcIdx = (m_recordReadHead + i) % m_recordCapacity;
        FactRecord rec = m_records[srcIdx];
        const size_t dstPayloadOff = outBatch.payloadBytes;
        if (rec.payloadSize > 0u) {
            (void)TryReadConfirmedPayload(rec, Span<uint8_t>(outBatch.payload.Data() + dstPayloadOff, rec.payloadSize));
            outBatch.payloadBytes += rec.payloadSize;
        }
        rec.payloadOffset = static_cast<uint32_t>(dstPayloadOff);
        outBatch.records[outBatch.recordCount++] = rec;
    }

    while (m_confirmedSteps > 0u) {
        const Result<ConfirmedStepMarker> step = ConsumeOldestStep();
        if (step.IsOk()) {
            outBatch.steps[outBatch.stepCount++] = step.Value();
        }
    }

    return Result<size_t>::Success(transferredRecords);
}

// ============================================================================
// FactReconciler
// ============================================================================

Result<void> FactReconciler::Initialize(uint64_t session, uint64_t worldKey, uint64_t correctionWindowTicks,
                                        size_t maxRecords) noexcept {
    if (session == 0u || worldKey == 0u || correctionWindowTicks == 0u || maxRecords == 0u ||
        maxRecords > kMaxWindowRecords) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid FactReconciler config");
    }
    m_session = session;
    m_worldKey = worldKey;
    m_windowTicks = correctionWindowTicks;
    m_maxEntries = maxRecords;
    m_acceptedTickHighWater = 0u;
    m_hasAcceptedAnyTick = false;
    m_deduplicatedCount = 0u;
    m_entryCount = 0u;
    m_initialized = true;
    return Result<void>::Success();
}

void FactReconciler::ResetForNewWorld(uint64_t newSession, uint64_t newWorldKey) noexcept {
    m_session = newSession;
    m_worldKey = newWorldKey;
    if (newSession == 0u || newWorldKey == 0u) {
        m_initialized = false;
    }
    m_acceptedTickHighWater = 0u;
    m_hasAcceptedAnyTick = false;
    m_deduplicatedCount = 0u;
    m_entryCount = 0u;
}

FactReconciler::WindowEntry* FactReconciler::FindEntry(const FactKey& key) noexcept {
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].active && m_entries[i].key == key) {
            return &m_entries[i];
        }
    }
    return nullptr;
}

const FactReconciler::WindowEntry* FactReconciler::FindEntry(const FactKey& key) const noexcept {
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].active && m_entries[i].key == key) {
            return &m_entries[i];
        }
    }
    return nullptr;
}

void FactReconciler::PruneExpiredEntries() noexcept {
    if (!m_hasAcceptedAnyTick || m_acceptedTickHighWater <= m_windowTicks) {
        return;
    }
    const uint64_t minRetainedTick = m_acceptedTickHighWater - m_windowTicks + 1u;
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].active && m_entries[i].key.tick >= minRetainedTick) {
            if (writeIdx != i) {
                m_entries[writeIdx] = m_entries[i];
            }
            ++writeIdx;
        }
    }
    m_entryCount = writeIdx;
}

Result<ReconcileAction> FactReconciler::AcceptNormalFact(const FactRecord& fact) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "FactReconciler not initialized");
    }
    if (!fact.key.IsValid() || fact.key.tick == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid FactKey or zero tick");
    }
    if (fact.key.session != m_session || fact.key.worldKey != m_worldKey) {
        return MakeTimeError(ErrorCode::CrossContext, "fact belongs to another session or world");
    }

    // Check if inside or older than already accepted ticks BEFORE computing next tick (avoids UINT64_MAX wraparound).
    if (m_hasAcceptedAnyTick && fact.key.tick <= m_acceptedTickHighWater) {
        const uint64_t minWindowTick =
            m_acceptedTickHighWater >= m_windowTicks ? (m_acceptedTickHighWater - m_windowTicks + 1u) : 1u;
        if (fact.key.tick < minWindowTick) {
            ++m_deduplicatedCount;
            return Result<ReconcileAction>::Success(ReconcileAction::DeduplicatedStale);
        }
        WindowEntry* existing = FindEntry(fact.key);
        if (existing != nullptr) {
            if (existing->payloadDigest == fact.payloadDigest) {
                ++m_deduplicatedCount;
                return Result<ReconcileAction>::Success(ReconcileAction::Deduplicated);
            }
            return MakeTimeError(ErrorCode::DuplicateKey,
                                 "fact digest conflict inside window; requires explicit correction batch");
        }
        // Previously accepted step did not have this key -> requires explicit correction batch.
        return MakeTimeError(ErrorCode::InvalidState,
                             "new fact for already-accepted tick requires explicit correction batch");
    }

    const uint64_t expectedNextTick = m_hasAcceptedAnyTick ? (m_acceptedTickHighWater + 1u) : 1u;
    // Detect tick gap — never guess missing ticks (particle-runtime.md §2).
    if (fact.key.tick > expectedNextTick) {
        return MakeTimeError(ErrorCode::InvalidState, "fact tick gap detected; missing prior step end");
    }

    // Current pending tick (tick == expectedNextTick): check duplicate within same tick.
    WindowEntry* existing = FindEntry(fact.key);
    if (existing != nullptr) {
        if (existing->payloadDigest == fact.payloadDigest) {
            ++m_deduplicatedCount;
            return Result<ReconcileAction>::Success(ReconcileAction::Deduplicated);
        }
        return MakeTimeError(ErrorCode::DuplicateKey, "conflicting duplicate fact key in pending tick");
    }

    if (!CheckQueueCapacity(m_maxEntries, m_entryCount, 0u, 1u)) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "fact reconciliation window full");
    }
    WindowEntry entry{};
    entry.key = fact.key;
    entry.payloadDigest = fact.payloadDigest;
    entry.dispatched = false;
    entry.active = true;
    m_entries[m_entryCount++] = entry;
    return Result<ReconcileAction>::Success(ReconcileAction::Accepted);
}

Result<void> FactReconciler::AdvanceStepEnd(uint64_t tick) noexcept {
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "FactReconciler not initialized");
    }
    if (tick == 0u) {
        return MakeTimeError(ErrorCode::InvalidArgument, "step end tick must be >= 1");
    }
    if (m_hasAcceptedAnyTick && tick <= m_acceptedTickHighWater) {
        // Redelivered step end inside accepted range: idempotent dedup (checked before +1 to avoid UINT64_MAX wrap).
        return Result<void>::Success();
    }
    const uint64_t expectedTick = m_hasAcceptedAnyTick ? (m_acceptedTickHighWater + 1u) : 1u;
    if (tick != expectedTick) {
        return MakeTimeError(ErrorCode::InvalidState, "step end tick gap detected");
    }
    m_acceptedTickHighWater = tick;
    m_hasAcceptedAnyTick = true;
    PruneExpiredEntries();
    return Result<void>::Success();
}

bool FactReconciler::MarkNotificationDispatched(const FactKey& key) noexcept {
    WindowEntry* entry = FindEntry(key);
    if (entry == nullptr) {
        return false;
    }
    entry->dispatched = true;
    return true;
}

bool FactReconciler::IsNotificationDispatched(const FactKey& key) const noexcept {
    const WindowEntry* entry = FindEntry(key);
    return entry != nullptr && entry->dispatched;
}

Result<void> FactReconciler::ApplyCorrectionBatch(uint64_t startTick, uint64_t endTick,
                                                  Span<const FactRecord> correctedFacts, Span<CorrectionDiff> outDiffs,
                                                  size_t& outDiffCount) noexcept {
    outDiffCount = 0u;
    if (!m_initialized) {
        return MakeTimeError(ErrorCode::InvalidState, "FactReconciler not initialized");
    }
    if (startTick == 0u || endTick < startTick) {
        return MakeTimeError(ErrorCode::InvalidArgument, "invalid correction tick range");
    }
    if (!m_hasAcceptedAnyTick || endTick > m_acceptedTickHighWater) {
        return MakeTimeError(ErrorCode::InvalidArgument, "correction range exceeds accepted ticks");
    }
    const uint64_t minWindowTick =
        m_acceptedTickHighWater >= m_windowTicks ? (m_acceptedTickHighWater - m_windowTicks + 1u) : 1u;
    if (startTick < minWindowTick) {
        return MakeTimeError(ErrorCode::InvalidArgument,
                             "correction startTick outside retention window; checkpoint rebuild required");
    }

    // Validate all incoming facts belong to [startTick, endTick] and this world, with no duplicates.
    for (size_t i = 0u; i < correctedFacts.Size(); ++i) {
        const FactRecord& f = correctedFacts[i];
        if (!f.key.IsValid() || f.key.session != m_session || f.key.worldKey != m_worldKey) {
            return MakeTimeError(ErrorCode::CrossContext, "invalid or foreign fact in correction batch");
        }
        if (f.key.tick < startTick || f.key.tick > endTick) {
            return MakeTimeError(ErrorCode::InvalidArgument, "correction fact outside declared range");
        }
        for (size_t j = 0u; j < i; ++j) {
            if (correctedFacts[j].key == f.key) {
                return MakeTimeError(ErrorCode::DuplicateKey, "duplicate key in correction batch");
            }
        }
    }

    // Preflight diff count and new entry capacity before mutating state.
    size_t requiredDiffs = 0u;
    size_t netNewEntries = 0u;
    size_t removedEntries = 0u;

    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (!m_entries[i].active || m_entries[i].key.tick < startTick || m_entries[i].key.tick > endTick) {
            continue;
        }
        bool found = false;
        for (size_t j = 0u; j < correctedFacts.Size(); ++j) {
            if (correctedFacts[j].key == m_entries[i].key) {
                found = true;
                break;
            }
        }
        ++requiredDiffs;
        if (!found) {
            ++removedEntries;
        }
    }
    for (size_t j = 0u; j < correctedFacts.Size(); ++j) {
        if (FindEntry(correctedFacts[j].key) == nullptr) {
            ++requiredDiffs;
            ++netNewEntries;
        }
    }
    if (requiredDiffs > outDiffs.Size()) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "correction diff output buffer too small");
    }
    if (!CheckQueueCapacity(m_maxEntries, m_entryCount - removedEntries, 0u, netNewEntries)) {
        return MakeTimeError(ErrorCode::OutOfCapacity, "correction batch exceeds window entry capacity");
    }

    // Apply existing entries in [startTick, endTick]: Keep, Replace, or Cancel.
    for (size_t i = 0u; i < m_entryCount; ++i) {
        WindowEntry& e = m_entries[i];
        if (!e.active || e.key.tick < startTick || e.key.tick > endTick) {
            continue;
        }
        const FactRecord* match = nullptr;
        for (size_t j = 0u; j < correctedFacts.Size(); ++j) {
            if (correctedFacts[j].key == e.key) {
                match = &correctedFacts[j];
                break;
            }
        }
        CorrectionDiff diff{};
        diff.key = e.key;
        diff.oldDigest = e.payloadDigest;
        if (match == nullptr) {
            diff.kind = CorrectionDiffKind::Cancel;
            diff.newDigest = 0u;
            diff.notificationSuppressed = e.dispatched;
            e.active = false;
        } else if (match->payloadDigest == e.payloadDigest) {
            diff.kind = CorrectionDiffKind::Keep;
            diff.newDigest = e.payloadDigest;
            diff.notificationSuppressed = e.dispatched;
        } else {
            diff.kind = CorrectionDiffKind::Replace;
            diff.newDigest = match->payloadDigest;
            diff.notificationSuppressed = e.dispatched;
            e.payloadDigest = match->payloadDigest;
        }
        outDiffs[outDiffCount++] = diff;
    }

    // Compact removed entries.
    size_t writeIdx = 0u;
    for (size_t i = 0u; i < m_entryCount; ++i) {
        if (m_entries[i].active) {
            if (writeIdx != i) {
                m_entries[writeIdx] = m_entries[i];
            }
            ++writeIdx;
        }
    }
    m_entryCount = writeIdx;

    // Create new entries.
    for (size_t j = 0u; j < correctedFacts.Size(); ++j) {
        const FactRecord& f = correctedFacts[j];
        if (FindEntry(f.key) == nullptr) {
            WindowEntry entry{};
            entry.key = f.key;
            entry.payloadDigest = f.payloadDigest;
            entry.dispatched = false;
            entry.active = true;
            m_entries[m_entryCount++] = entry;

            CorrectionDiff diff{};
            diff.key = f.key;
            diff.kind = CorrectionDiffKind::Create;
            diff.oldDigest = 0u;
            diff.newDigest = f.payloadDigest;
            diff.notificationSuppressed = false;
            outDiffs[outDiffCount++] = diff;
        }
    }

    return Result<void>::Success();
}

} // namespace nova::presentation::time
