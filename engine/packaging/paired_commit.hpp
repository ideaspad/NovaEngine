#pragma once

#include <stddef.h>
#include <stdint.h>

#include "crypto_verify.hpp"
#include "sequence/error.hpp"
#include "update_policy.hpp"

namespace nova::pkg {

inline constexpr size_t kMaxSavePartitions = 8;

enum class UpdateStage : uint8_t {
    Idle = 0,
    Checking,
    VerifyingManifest,
    DownloadingStaging,
    VerifyingPayload,
    Preparing,
    Trial,
    HealthCheck,
    Committing,
    Committed,
    RollingBack,
    RepairRequired,
};

enum class FaultPoint : uint8_t {
    None = 0,
    BeforeDownloadComplete,
    DuringMigration,
    BeforeTrialMarker,
    DuringHealthCheck,
    HealthCheckTimeout,
    BeforeCommitVoucher,
    AfterCommitVoucherBeforeIndex,
    QuotaExhausted,
};

enum class RecoveryOutcome : uint8_t {
    CleanActive = 0,
    RecoveredPreviousPair,
    RecoveredCommittedPair,
    RolledBackAfterTrialFailure,
    RepairRequiredPreservedNewSave,
    RepairRequiredRevokedFallback,
};

// Atomic pairing record binding content digest, save partition, migration baseline,
// security floor, and monotonic commit generation (docs/packaging.md §6.2).
struct PairedRecord {
    Digest32 contentDigest{};
    uint32_t contentVersion = 0;
    uint32_t savePartitionId = 0;
    uint64_t saveRevision = 0;
    uint64_t migrationBaselineRev = 0;
    uint32_t securityVersion = 0;
    uint32_t minSecurityVersion = 0;
    uint32_t minReadableContentVersion = 0;
    uint64_t commitGen = 0;
    uint64_t recordChecksum = 0;
    bool valid = false;
};

struct SavePartitionState {
    uint32_t partitionId = 0;
    uint64_t saveRevision = 0;
    uint32_t writtenByContentVersion = 0;
    uint32_t minReadableContentVersion = 0;
    uint64_t payloadChecksum = 0;
    bool valid = false;
};

struct TrialMarker {
    bool active = false;
    Digest32 candidateDigest{};
    uint32_t candidateVersion = 0;
    uint32_t consecutiveFailures = 0;
    uint32_t maxConsecutiveFailures = 2;
    bool healthConfirmed = false;
    // Zero means unknown. Equal content digests can span multiple commits.
    uint64_t expectedCommitGen = 0;
};

struct UpdateTransactionReport {
    bool committed = false;
    UpdateStage finalStage = UpdateStage::Idle;
    ErrorCode updateError = ErrorCode::Ok;
    VerifyRejectionReason verifyReason = VerifyRejectionReason::None;
    RecoveryOutcome recoveryOutcome = RecoveryOutcome::CleanActive;
    PairedRecord activePair{};
    uint64_t preservedSaveRevision = 0;
    bool remigratedOnConcurrentSave = false;
};

// Trial sandbox guard: blocks payment, reward, cloud writes, and formal save overwrite during Trial.
class TrialSandboxGuard {
public:
    void BeginTrial() noexcept { m_inTrial = true; }
    void EndTrial() noexcept { m_inTrial = false; }
    [[nodiscard]] bool IsInTrial() const noexcept { return m_inTrial; }

    [[nodiscard]] ErrorCode TryPayment() noexcept;
    [[nodiscard]] ErrorCode TryGrantReward() noexcept;
    [[nodiscard]] ErrorCode TryCloudWrite() noexcept;
    [[nodiscard]] ErrorCode TryOverwriteFormalSave() noexcept;

    [[nodiscard]] uint32_t BlockedAttempts() const noexcept { return m_blockedAttempts; }

private:
    bool m_inTrial = false;
    uint32_t m_blockedAttempts = 0;
};

// Fault-injectable dual-slot durable store modeling atomic commit vouchers,
// staging area, save partitions, and trusted monotonic MinSecurityVersion.
class FaultInjectablePairedStore {
public:
    void Reset(uint64_t quotaBytes = 64u * 1024u * 1024u) noexcept;

    // Seed initial active pair (e.g., Content A v1 + Save Partition 1 at revision 41).
    [[nodiscard]] ErrorCode SeedActivePair(const PairedRecord& initialPair,
                                           const SavePartitionState& initialSave) noexcept;

    // Write a new save within the currently selected partition (never crosses partitions).
    [[nodiscard]] ErrorCode WriteFormalSave(uint32_t partitionId,
                                            uint64_t newRevision,
                                            uint32_t contentVersion,
                                            uint32_t minReadableContentVersion,
                                            uint64_t payloadChecksum) noexcept;

    [[nodiscard]] const SavePartitionState* FindPartition(uint32_t partitionId) const noexcept;
    [[nodiscard]] SavePartitionState* FindPartitionMutable(uint32_t partitionId) noexcept;
    [[nodiscard]] ErrorCode AllocateOrUpdatePartition(const SavePartitionState& state) noexcept;

    [[nodiscard]] bool WriteCommitVoucher(const PairedRecord& record, bool updateIndex) noexcept;
    [[nodiscard]] bool ReadBestValidVoucher(PairedRecord& outLatest, PairedRecord& outPrevious) const noexcept;

    void SetActiveIndexSlot(uint32_t slotIndex) noexcept { m_activeIndexSlot = slotIndex & 1u; }
    [[nodiscard]] uint32_t ActiveIndexSlot() const noexcept { return m_activeIndexSlot; }

    void SetTrialMarker(const TrialMarker& marker) noexcept { m_trialMarker = marker; }
    [[nodiscard]] const TrialMarker& GetTrialMarker() const noexcept { return m_trialMarker; }
    void ClearTrialMarker() noexcept { m_trialMarker = TrialMarker{}; }

    void SetStagedBytes(uint64_t bytes) noexcept { m_stagedBytes = bytes; }
    [[nodiscard]] uint64_t StagedBytes() const noexcept { return m_stagedBytes; }
    [[nodiscard]] uint64_t QuotaBytes() const noexcept { return m_quotaBytes; }
    void ClearStaging() noexcept { m_stagedBytes = 0; }

    void SetTrustedMinSecurityVersion(uint32_t floor) noexcept {
        if (floor > m_trustedMinSecurityVersion) {
            m_trustedMinSecurityVersion = floor;
        }
    }
    [[nodiscard]] uint32_t TrustedMinSecurityVersion() const noexcept { return m_trustedMinSecurityVersion; }

    // Simulates sudden power loss: discards volatile state while keeping durable vouchers,
    // durable trial marker, and durable save partitions intact.
    void SimulatePowerLoss() noexcept;

    [[nodiscard]] static uint64_t ComputeRecordChecksum(const PairedRecord& record) noexcept;
    [[nodiscard]] static bool IsRecordChecksumValid(const PairedRecord& record) noexcept;

private:
    friend class PairedUpdateCoordinator;
    [[nodiscard]] bool ReadVoucherSlots(PairedRecord& latest, PairedRecord& previous,
                                        uint32_t& latestSlot) const noexcept;
    [[nodiscard]] const PairedRecord& SelectedVoucher() const noexcept {
        return m_voucherSlots[m_activeIndexSlot];
    }

    PairedRecord m_voucherSlots[2]{};
    uint32_t m_activeIndexSlot = 0;
    SavePartitionState m_partitions[kMaxSavePartitions]{};
    size_t m_partitionCount = 0;
    TrialMarker m_trialMarker{};
    uint64_t m_quotaBytes = 0;
    uint64_t m_stagedBytes = 0;
    uint32_t m_trustedMinSecurityVersion = 1;
};

struct CandidateUpdateParams {
    UpdateManifest manifest{};
    Span<const UpdatePayloadData> payloads{};
    uint32_t targetSavePartitionId = 2;
    uint32_t migratedMinReadableContentVersion = 2;
    uint64_t simulatedConcurrentFormalSaveRev = 0; // If >0, simulates a formal save advancing during prepare.
    FaultPoint injectFault = FaultPoint::None;
    uint32_t maxConsecutiveFailures = 2;
};

// Orchestrates transactional content+save paired commit & crash recovery (REL-02).
class PairedUpdateCoordinator {
public:
    PairedUpdateCoordinator(FaultInjectablePairedStore& store, ReleaseKeyRing& keyRing) noexcept
        : m_store(store), m_keyRing(keyRing) {}

    [[nodiscard]] UpdateTransactionReport ExecuteUpdate(const ShellCapabilities& capabilities,
                                                        const CandidateUpdateParams& params,
                                                        TrialSandboxGuard* optionalSandbox = nullptr) noexcept;

    // Simulates repeated boot crashes after commit; triggers recovery check.
    [[nodiscard]] UpdateTransactionReport RecordBootFailureAndRecover() noexcept;

    // Cold-boot recovery evaluating dual-slot vouchers, trial markers, save compatibility,
    // revocation list, and MinSecurityVersion.
    [[nodiscard]] UpdateTransactionReport RecoverOnBoot() noexcept;

private:
    [[nodiscard]] UpdateTransactionReport Recover(bool recordFailure) noexcept;

    FaultInjectablePairedStore& m_store;
    ReleaseKeyRing& m_keyRing;
};

[[nodiscard]] const char* RecoveryOutcomeName(RecoveryOutcome outcome) noexcept;

} // namespace nova::pkg
