#include "paired_commit.hpp"

#include <string.h>

#include "hash/hash.hpp"

namespace nova::pkg {

ErrorCode TrialSandboxGuard::TryPayment() noexcept {
    if (m_inTrial) {
        ++m_blockedAttempts;
        return ErrorCode::InvalidState;
    }
    return ErrorCode::Ok;
}

ErrorCode TrialSandboxGuard::TryGrantReward() noexcept {
    if (m_inTrial) {
        ++m_blockedAttempts;
        return ErrorCode::InvalidState;
    }
    return ErrorCode::Ok;
}

ErrorCode TrialSandboxGuard::TryCloudWrite() noexcept {
    if (m_inTrial) {
        ++m_blockedAttempts;
        return ErrorCode::InvalidState;
    }
    return ErrorCode::Ok;
}

ErrorCode TrialSandboxGuard::TryOverwriteFormalSave() noexcept {
    if (m_inTrial) {
        ++m_blockedAttempts;
        return ErrorCode::InvalidState;
    }
    return ErrorCode::Ok;
}

void FaultInjectablePairedStore::Reset(uint64_t quotaBytes) noexcept {
    m_voucherSlots[0] = PairedRecord{};
    m_voucherSlots[1] = PairedRecord{};
    m_activeIndexSlot = 0;
    for (size_t i = 0; i < kMaxSavePartitions; ++i) {
        m_partitions[i] = SavePartitionState{};
    }
    m_partitionCount = 0;
    m_trialMarker = TrialMarker{};
    m_quotaBytes = quotaBytes;
    m_stagedBytes = 0;
    m_trustedMinSecurityVersion = 1;
}

uint64_t FaultInjectablePairedStore::ComputeRecordChecksum(const PairedRecord& record) noexcept {
    uint64_t h = Hash64(record.contentDigest.bytes, kSha256Size, UINT64_C(0x50414952));
    h = Mix64(h ^ static_cast<uint64_t>(record.contentVersion));
    h = Mix64(h ^ static_cast<uint64_t>(record.savePartitionId));
    h = Mix64(h ^ record.saveRevision);
    h = Mix64(h ^ record.migrationBaselineRev);
    h = Mix64(h ^ static_cast<uint64_t>(record.securityVersion));
    h = Mix64(h ^ static_cast<uint64_t>(record.minSecurityVersion));
    h = Mix64(h ^ static_cast<uint64_t>(record.minReadableContentVersion));
    h = Mix64(h ^ record.commitGen);
    return h;
}

bool FaultInjectablePairedStore::IsRecordChecksumValid(const PairedRecord& record) noexcept {
    if (!record.valid || record.commitGen == 0) {
        return false;
    }
    return record.recordChecksum == ComputeRecordChecksum(record);
}

ErrorCode FaultInjectablePairedStore::SeedActivePair(const PairedRecord& initialPair,
                                                     const SavePartitionState& initialSave) noexcept {
    if (initialPair.savePartitionId != initialSave.partitionId || !initialSave.valid) {
        return ErrorCode::InvalidArgument;
    }
    const ErrorCode partErr = AllocateOrUpdatePartition(initialSave);
    if (partErr != ErrorCode::Ok) {
        return partErr;
    }
    PairedRecord stamped = initialPair;
    stamped.valid = true;
    if (stamped.commitGen == 0) {
        stamped.commitGen = 1;
    }
    stamped.recordChecksum = ComputeRecordChecksum(stamped);
    m_voucherSlots[0] = stamped;
    m_activeIndexSlot = 0;
    SetTrustedMinSecurityVersion(stamped.minSecurityVersion);
    return ErrorCode::Ok;
}

ErrorCode FaultInjectablePairedStore::WriteFormalSave(uint32_t partitionId,
                                                      uint64_t newRevision,
                                                      uint32_t contentVersion,
                                                      uint32_t minReadableContentVersion,
                                                      uint64_t payloadChecksum) noexcept {
    SavePartitionState* part = FindPartitionMutable(partitionId);
    if (part == nullptr) {
        return ErrorCode::NotFound;
    }
    if (newRevision <= part->saveRevision) {
        return ErrorCode::InvalidState;
    }
    part->saveRevision = newRevision;
    part->writtenByContentVersion = contentVersion;
    part->minReadableContentVersion = minReadableContentVersion;
    part->payloadChecksum = payloadChecksum;
    part->valid = true;

    // Also keep active voucher's latest save revision metadata coherent inside the active partition.
    PairedRecord& activeSlot = m_voucherSlots[m_activeIndexSlot & 1u];
    if (IsRecordChecksumValid(activeSlot) && activeSlot.savePartitionId == partitionId) {
        activeSlot.saveRevision = newRevision;
        activeSlot.minReadableContentVersion = minReadableContentVersion;
        activeSlot.recordChecksum = ComputeRecordChecksum(activeSlot);
    }
    return ErrorCode::Ok;
}

const SavePartitionState* FaultInjectablePairedStore::FindPartition(uint32_t partitionId) const noexcept {
    for (size_t i = 0; i < m_partitionCount; ++i) {
        if (m_partitions[i].partitionId == partitionId && m_partitions[i].valid) {
            return &m_partitions[i];
        }
    }
    return nullptr;
}

SavePartitionState* FaultInjectablePairedStore::FindPartitionMutable(uint32_t partitionId) noexcept {
    for (size_t i = 0; i < m_partitionCount; ++i) {
        if (m_partitions[i].partitionId == partitionId) {
            return &m_partitions[i];
        }
    }
    return nullptr;
}

ErrorCode FaultInjectablePairedStore::AllocateOrUpdatePartition(const SavePartitionState& state) noexcept {
    for (size_t i = 0; i < m_partitionCount; ++i) {
        if (m_partitions[i].partitionId == state.partitionId) {
            m_partitions[i] = state;
            return ErrorCode::Ok;
        }
    }
    if (m_partitionCount >= kMaxSavePartitions) {
        return ErrorCode::OutOfCapacity;
    }
    m_partitions[m_partitionCount++] = state;
    return ErrorCode::Ok;
}

bool FaultInjectablePairedStore::WriteCommitVoucher(const PairedRecord& record, bool updateIndex) noexcept {
    const uint32_t targetSlot = (m_activeIndexSlot ^ 1u) & 1u;
    PairedRecord stamped = record;
    stamped.valid = true;
    stamped.recordChecksum = ComputeRecordChecksum(stamped);
    m_voucherSlots[targetSlot] = stamped;
    SetTrustedMinSecurityVersion(stamped.minSecurityVersion);
    if (updateIndex) {
        m_activeIndexSlot = targetSlot;
    }
    return true;
}

bool FaultInjectablePairedStore::ReadBestValidVoucher(PairedRecord& outLatest,
                                                      PairedRecord& outPrevious) const noexcept {
    uint32_t slot = 0u;
    return ReadVoucherSlots(outLatest, outPrevious, slot);
}

bool FaultInjectablePairedStore::ReadVoucherSlots(PairedRecord& latest, PairedRecord& previous,
                                                 uint32_t& latestSlot) const noexcept {
    const bool valid0 = IsRecordChecksumValid(m_voucherSlots[0]);
    const bool valid1 = IsRecordChecksumValid(m_voucherSlots[1]);
    latest = PairedRecord{};
    previous = PairedRecord{};
    if (!valid0 && !valid1) {
        return false;
    }
    latestSlot = valid1 && (!valid0 || m_voucherSlots[1].commitGen > m_voucherSlots[0].commitGen) ? 1u : 0u;
    latest = m_voucherSlots[latestSlot];
    if (valid0 && valid1) {
        previous = m_voucherSlots[latestSlot ^ 1u];
    }
    return true;
}

void FaultInjectablePairedStore::SimulatePowerLoss() noexcept {
    // Power loss leaves durable commit vouchers, trial marker, and save partitions intact,
    // while incomplete volatile staging work must be reconciled on next boot.
}

UpdateTransactionReport PairedUpdateCoordinator::ExecuteUpdate(const ShellCapabilities& capabilities,
                                                               const CandidateUpdateParams& params,
                                                               TrialSandboxGuard* optionalSandbox) noexcept {
    UpdateTransactionReport report{};
    PairedRecord currentActive{};
    PairedRecord previousActive{};
    if (!m_store.ReadBestValidVoucher(currentActive, previousActive)) {
        report.finalStage = UpdateStage::RepairRequired;
        report.updateError = ErrorCode::InvalidState;
        report.recoveryOutcome = RecoveryOutcome::RepairRequiredPreservedNewSave;
        return report;
    }
    report.activePair = currentActive;

    // Effective capabilities must respect the trusted monotonic MinSecurityVersion floor.
    ShellCapabilities effectiveCaps = capabilities;
    if (m_store.TrustedMinSecurityVersion() > effectiveCaps.minSecurityVersion) {
        effectiveCaps.minSecurityVersion = m_store.TrustedMinSecurityVersion();
    }

    // Stage 1-2: Check & VerifyManifest
    report.finalStage = UpdateStage::VerifyingManifest;
    const UpdateVerificationReport verify =
        VerifyContentUpdate(effectiveCaps, m_keyRing, params.manifest, params.payloads);
    if (!verify.accepted) {
        report.updateError = ErrorCode::IncompatibleContent;
        report.verifyReason = verify.reason;
        report.finalStage = UpdateStage::Idle;
        report.recoveryOutcome = RecoveryOutcome::CleanActive;
        report.activePair = currentActive;
        return report;
    }

    // Reserve a nonzero generation before staging, without mutating the active pair.
    if (currentActive.commitGen == UINT64_MAX) {
        report.updateError = ErrorCode::OutOfCapacity;
        report.finalStage = UpdateStage::RollingBack;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        return report;
    }

    // Stage 3: Download Staging (check quota & fault injection)
    report.finalStage = UpdateStage::DownloadingStaging;
    uint64_t totalBytes = 0;
    bool sizeOverflow = false;
    for (size_t i = 0; i < params.manifest.itemCount; ++i) {
        const uint64_t itemSize = params.manifest.items[i].sizeBytes;
        if (itemSize > UINT64_MAX - totalBytes) {
            sizeOverflow = true;
            break;
        }
        totalBytes += itemSize;
    }
    if (sizeOverflow || params.injectFault == FaultPoint::QuotaExhausted || totalBytes > m_store.QuotaBytes()) {
        m_store.ClearStaging();
        report.updateError = ErrorCode::QuotaExceeded;
        report.finalStage = UpdateStage::RollingBack;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        report.activePair = currentActive;
        return report;
    }
    m_store.SetStagedBytes(totalBytes);
    if (params.injectFault == FaultPoint::BeforeDownloadComplete) {
        m_store.SimulatePowerLoss();
        UpdateTransactionReport rec = RecoverOnBoot();
        rec.updateError = ErrorCode::IOError;
        return rec;
    }

    // Stage 4-5: VerifyPayload & Prepare migrated save copy in isolated candidate partition
    report.finalStage = UpdateStage::Preparing;
    const SavePartitionState* formalSave = m_store.FindPartition(currentActive.savePartitionId);
    if (formalSave == nullptr) {
        report.updateError = ErrorCode::NotFound;
        report.finalStage = UpdateStage::RepairRequired;
        return report;
    }
    if (params.targetSavePartitionId == 0u || params.targetSavePartitionId == currentActive.savePartitionId) {
        m_store.ClearStaging();
        report.updateError = ErrorCode::InvalidArgument;
        report.finalStage = UpdateStage::RollingBack;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        report.activePair = currentActive;
        return report;
    }
    uint64_t migrationBaselineRev = formalSave->saveRevision;
    SavePartitionState candidateSave{};
    candidateSave.partitionId = params.targetSavePartitionId;
    candidateSave.saveRevision = migrationBaselineRev;
    candidateSave.writtenByContentVersion = params.manifest.contentVersion;
    candidateSave.minReadableContentVersion = params.migratedMinReadableContentVersion;
    candidateSave.payloadChecksum = Mix64(formalSave->payloadChecksum ^ params.manifest.contentVersion);
    candidateSave.valid = true;

    if (params.injectFault == FaultPoint::DuringMigration) {
        m_store.SimulatePowerLoss();
        UpdateTransactionReport rec = RecoverOnBoot();
        rec.updateError = ErrorCode::IOError;
        return rec;
    }
    if (m_store.AllocateOrUpdatePartition(candidateSave) != ErrorCode::Ok) {
        report.updateError = ErrorCode::OutOfCapacity;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        report.activePair = currentActive;
        return report;
    }

    // Stage 6: Trial in isolated world (persistent TrialMarker set before launch)
    report.finalStage = UpdateStage::Trial;
    if (params.injectFault == FaultPoint::BeforeTrialMarker) {
        m_store.SimulatePowerLoss();
        UpdateTransactionReport rec = RecoverOnBoot();
        rec.updateError = ErrorCode::IOError;
        return rec;
    }
    TrialMarker marker{};
    marker.active = true;
    marker.candidateDigest = params.manifest.logicContentDigest;
    marker.candidateVersion = params.manifest.contentVersion;
    marker.expectedCommitGen = currentActive.commitGen + 1u;
    marker.consecutiveFailures = 0;
    marker.maxConsecutiveFailures = params.maxConsecutiveFailures;
    marker.healthConfirmed = false;
    m_store.SetTrialMarker(marker);

    if (optionalSandbox != nullptr) {
        optionalSandbox->BeginTrial();
        // Exercise sandbox invariants: trial cannot perform real commerce or overwrite formal save.
        (void)optionalSandbox->TryPayment();
        (void)optionalSandbox->TryGrantReward();
        (void)optionalSandbox->TryCloudWrite();
        (void)optionalSandbox->TryOverwriteFormalSave();
    }

    // Stage 7: Health Check
    report.finalStage = UpdateStage::HealthCheck;
    if (params.injectFault == FaultPoint::DuringHealthCheck ||
        params.injectFault == FaultPoint::HealthCheckTimeout) {
        if (optionalSandbox != nullptr) {
            optionalSandbox->EndTrial();
        }
        m_store.ClearStaging();
        m_store.ClearTrialMarker();
        report.updateError =
            params.injectFault == FaultPoint::HealthCheckTimeout ? ErrorCode::Canceled : ErrorCode::InvalidState;
        report.finalStage = UpdateStage::RollingBack;
        report.recoveryOutcome = RecoveryOutcome::RolledBackAfterTrialFailure;
        report.activePair = currentActive;
        return report;
    }

    if (optionalSandbox != nullptr) {
        optionalSandbox->EndTrial();
    }

    // Check if formal save advanced while preparing in background; if so, re-migrate under write lock!
    if (params.simulatedConcurrentFormalSaveRev > migrationBaselineRev) {
        const ErrorCode formalErr = m_store.WriteFormalSave(currentActive.savePartitionId,
                                                            params.simulatedConcurrentFormalSaveRev,
                                                            currentActive.contentVersion,
                                                            currentActive.minReadableContentVersion,
                                                            Mix64(params.simulatedConcurrentFormalSaveRev));
        if (formalErr != ErrorCode::Ok) {
            m_store.ClearStaging();
            m_store.ClearTrialMarker();
            report.updateError = formalErr;
            report.finalStage = UpdateStage::RollingBack;
            report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
            report.activePair = currentActive;
            return report;
        }
        const SavePartitionState* updatedFormal = m_store.FindPartition(currentActive.savePartitionId);
        if (updatedFormal != nullptr) {
            migrationBaselineRev = updatedFormal->saveRevision;
            candidateSave.saveRevision = migrationBaselineRev;
            candidateSave.payloadChecksum = Mix64(updatedFormal->payloadChecksum ^ params.manifest.contentVersion);
            const ErrorCode remigErr = m_store.AllocateOrUpdatePartition(candidateSave);
            if (remigErr != ErrorCode::Ok) {
                m_store.ClearStaging();
                m_store.ClearTrialMarker();
                report.updateError = remigErr;
                report.finalStage = UpdateStage::RollingBack;
                report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
                report.activePair = currentActive;
                return report;
            }
            report.remigratedOnConcurrentSave = true;
        }
    }

    // Stage 8: Atomic Commit via dual-slot commit voucher
    report.finalStage = UpdateStage::Committing;
    PairedRecord nextPair{};
    nextPair.contentDigest = params.manifest.logicContentDigest;
    nextPair.contentVersion = params.manifest.contentVersion;
    nextPair.savePartitionId = candidateSave.partitionId;
    nextPair.saveRevision = candidateSave.saveRevision;
    nextPair.migrationBaselineRev = migrationBaselineRev;
    nextPair.securityVersion = params.manifest.securityVersion;
    nextPair.minSecurityVersion = verify.effectiveMinSecurityVersion;
    nextPair.minReadableContentVersion = candidateSave.minReadableContentVersion;
    nextPair.commitGen = marker.expectedCommitGen;
    nextPair.valid = true;

    if (params.injectFault == FaultPoint::BeforeCommitVoucher) {
        // Power loss BEFORE commit voucher is written -> next boot must recover complete A!
        m_store.SimulatePowerLoss();
        UpdateTransactionReport rec = RecoverOnBoot();
        rec.updateError = ErrorCode::IOError;
        return rec;
    }

    if (params.injectFault == FaultPoint::AfterCommitVoucherBeforeIndex) {
        // Power loss AFTER commit voucher is durably written, BEFORE active index pointer flips ->
        // next boot must recognize higher commitGen voucher and complete/recover complete B!
        if (!m_store.WriteCommitVoucher(nextPair, false)) {
            m_store.ClearStaging();
            m_store.ClearTrialMarker();
            report.updateError = ErrorCode::IOError;
            report.finalStage = UpdateStage::RollingBack;
            report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
            report.activePair = currentActive;
            return report;
        }
        m_store.SimulatePowerLoss();
        UpdateTransactionReport rec = RecoverOnBoot();
        rec.updateError = ErrorCode::IOError;
        return rec;
    }

    if (!m_store.WriteCommitVoucher(nextPair, true)) {
        m_store.ClearStaging();
        m_store.ClearTrialMarker();
        report.updateError = ErrorCode::IOError;
        report.finalStage = UpdateStage::RollingBack;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        report.activePair = currentActive;
        return report;
    }
    m_store.ClearStaging();
    TrialMarker confirmed = m_store.GetTrialMarker();
    confirmed.healthConfirmed = true;
    confirmed.active = false;
    m_store.SetTrialMarker(confirmed);

    report.committed = true;
    report.finalStage = UpdateStage::Committed;
    report.updateError = ErrorCode::Ok;
    report.recoveryOutcome = RecoveryOutcome::CleanActive;
    report.activePair = m_store.SelectedVoucher();
    report.preservedSaveRevision = nextPair.saveRevision;
    return report;
}

UpdateTransactionReport PairedUpdateCoordinator::RecordBootFailureAndRecover() noexcept {
    return Recover(true);
}

UpdateTransactionReport PairedUpdateCoordinator::RecoverOnBoot() noexcept {
    return Recover(false);
}

UpdateTransactionReport PairedUpdateCoordinator::Recover(bool recordFailure) noexcept {
    UpdateTransactionReport report{};
    PairedRecord latest{};
    PairedRecord previous{};
    uint32_t latestSlot = 0u;
    if (!m_store.ReadVoucherSlots(latest, previous, latestSlot)) {
        report.finalStage = UpdateStage::RepairRequired;
        report.updateError = ErrorCode::InvalidState;
        report.recoveryOutcome = RecoveryOutcome::RepairRequiredPreservedNewSave;
        return report;
    }

    // Reconcile index slot if commit voucher succeeded before index pointer updated.
    const SavePartitionState* latestSave = m_store.FindPartition(latest.savePartitionId);
    const uint64_t currentSaveRev = latestSave != nullptr ? latestSave->saveRevision : latest.saveRevision;
    const uint32_t currentMinReadable =
        latestSave != nullptr ? latestSave->minReadableContentVersion : latest.minReadableContentVersion;
    report.preservedSaveRevision = currentSaveRev;

    // A valid voucher can become ineligible after the policy changes. Do not
    // publish it, adjust the slot, or discard trial evidence until admitted.
    const auto eligibility = [this](const PairedRecord& pair) noexcept {
        if (m_keyRing.IsContentRevoked(pair.contentDigest)) {
            return VerifyRejectionReason::RevokedContent;
        }
        return pair.securityVersion < m_store.TrustedMinSecurityVersion()
                   ? VerifyRejectionReason::SecurityVersionDowngrade
                   : VerifyRejectionReason::None;
    };
    report.verifyReason = eligibility(latest);
    if (report.verifyReason != VerifyRejectionReason::None) {
        report.finalStage = UpdateStage::RepairRequired;
        report.updateError = ErrorCode::IncompatibleContent;
        report.recoveryOutcome = RecoveryOutcome::RepairRequiredRevokedFallback;
        return report;
    }
    m_store.SetActiveIndexSlot(latestSlot);
    TrialMarker marker = m_store.GetTrialMarker();
    if (recordFailure) {
        // A recovered commit clears its marker. Anchor the next failure to
        // the selected content instead of treating it as an interrupted trial.
        if (!marker.active) {
            marker.candidateDigest = latest.contentDigest;
            marker.candidateVersion = latest.contentVersion;
            marker.expectedCommitGen = latest.commitGen;
        }
        marker.active = true;
        marker.healthConfirmed = false;
        // Zero denotes an interrupted commit. A long-lived repair state must never wrap to zero.
        if (marker.consecutiveFailures != UINT32_MAX) {
            ++marker.consecutiveFailures;
        }
        if (marker.maxConsecutiveFailures == 0) {
            marker.maxConsecutiveFailures = 2;
        }
        m_store.SetTrialMarker(marker);
    }

    // Case A: Commit voucher was written with higher commitGen before power loss (index lagged behind).
    const bool matchesLatest = marker.expectedCommitGen != 0u && marker.expectedCommitGen == latest.commitGen &&
                               marker.candidateVersion == latest.contentVersion &&
                               marker.candidateDigest.Equals(latest.contentDigest);
    const bool candidateCommitted = marker.active && !marker.healthConfirmed && matchesLatest &&
                                    marker.consecutiveFailures == 0;
    if (candidateCommitted) {
        // Complete commit recovery cleanly onto B.
        m_store.ClearStaging();
        m_store.ClearTrialMarker();
        report.committed = true;
        report.finalStage = UpdateStage::Committed;
        report.recoveryOutcome = RecoveryOutcome::RecoveredCommittedPair;
        report.activePair = latest;
        report.preservedSaveRevision = currentSaveRev;
        return report;
    }

    // Case B: Power loss occurred before commit voucher (latest is still A, staged/trial B was incomplete).
    if (marker.active && !matchesLatest) {
        m_store.ClearStaging();
        m_store.ClearTrialMarker();
        report.committed = false;
        report.finalStage = UpdateStage::Idle;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        report.activePair = latest;
        report.preservedSaveRevision = currentSaveRev;
        return report;
    }

    // Case C: Committed content B crashed repeatedly after commit -> evaluate whether fallback to A is safe.
    if (marker.active && marker.consecutiveFailures >= marker.maxConsecutiveFailures) {
        // Rule 1: If active partition already has new save unreadable by previous content A (e.g. save 43),
        // MUST preserve save 43 and enter RepairRequired — NEVER downgrade content back to A!
        if (!previous.valid || currentMinReadable > previous.contentVersion) {
            report.committed = false;
            report.finalStage = UpdateStage::RepairRequired;
            report.updateError = ErrorCode::IncompatibleContent;
            report.recoveryOutcome = RecoveryOutcome::RepairRequiredPreservedNewSave;
            report.activePair = latest;
            report.preservedSaveRevision = currentSaveRev;
            return report;
        }
        // Rule 2: If previous content A was revoked or violates trusted MinSecurityVersion ->
        // MUST NOT roll back to revoked/insecure A; enter RepairRequired!
        report.verifyReason = eligibility(previous);
        if (report.verifyReason != VerifyRejectionReason::None) {
            report.committed = false;
            report.finalStage = UpdateStage::RepairRequired;
            report.updateError = ErrorCode::IncompatibleContent;
            report.recoveryOutcome = RecoveryOutcome::RepairRequiredRevokedFallback;
            report.activePair = latest;
            report.preservedSaveRevision = currentSaveRev;
            return report;
        }
        // Safe rollback to previous compatible non-revoked pair.
        if (latest.commitGen == UINT64_MAX) {
            report.committed = false;
            report.finalStage = UpdateStage::RepairRequired;
            report.updateError = ErrorCode::OutOfCapacity;
            report.recoveryOutcome = RecoveryOutcome::RepairRequiredPreservedNewSave;
            report.activePair = latest;
            report.preservedSaveRevision = currentSaveRev;
            return report;
        }
        PairedRecord rolledBack = previous;
        rolledBack.commitGen = latest.commitGen + 1u;
        rolledBack.minSecurityVersion = m_store.TrustedMinSecurityVersion();
        if (!m_store.WriteCommitVoucher(rolledBack, true)) {
            report.committed = false;
            report.finalStage = UpdateStage::RepairRequired;
            report.updateError = ErrorCode::IOError;
            report.recoveryOutcome = RecoveryOutcome::RepairRequiredPreservedNewSave;
            report.activePair = latest;
            report.preservedSaveRevision = currentSaveRev;
            return report;
        }
        m_store.ClearTrialMarker();
        report.committed = false;
        report.finalStage = UpdateStage::RollingBack;
        report.recoveryOutcome = RecoveryOutcome::RolledBackAfterTrialFailure;
        report.activePair = m_store.SelectedVoucher();
        const SavePartitionState* prevSave = m_store.FindPartition(previous.savePartitionId);
        report.preservedSaveRevision = prevSave != nullptr ? prevSave->saveRevision : previous.saveRevision;
        return report;
    }

    // Case D: Staging residue without active trial -> discard staging, recover latest committed pair.
    if (m_store.StagedBytes() > 0) {
        m_store.ClearStaging();
        report.finalStage = UpdateStage::Idle;
        report.recoveryOutcome = RecoveryOutcome::RecoveredPreviousPair;
        report.activePair = latest;
        report.preservedSaveRevision = currentSaveRev;
        return report;
    }

    report.finalStage = UpdateStage::Idle;
    report.recoveryOutcome = RecoveryOutcome::CleanActive;
    report.activePair = latest;
    report.preservedSaveRevision = currentSaveRev;
    return report;
}

const char* RecoveryOutcomeName(RecoveryOutcome outcome) noexcept {
    switch (outcome) {
        case RecoveryOutcome::CleanActive: return "CleanActive";
        case RecoveryOutcome::RecoveredPreviousPair: return "RecoveredPreviousPair";
        case RecoveryOutcome::RecoveredCommittedPair: return "RecoveredCommittedPair";
        case RecoveryOutcome::RolledBackAfterTrialFailure: return "RolledBackAfterTrialFailure";
        case RecoveryOutcome::RepairRequiredPreservedNewSave: return "RepairRequiredPreservedNewSave";
        case RecoveryOutcome::RepairRequiredRevokedFallback: return "RepairRequiredRevokedFallback";
    }
    return "Unknown";
}

} // namespace nova::pkg
