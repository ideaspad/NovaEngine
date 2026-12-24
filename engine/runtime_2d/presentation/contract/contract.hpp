#pragma once

// P01 Presentation Common Protocol - Umbrella Header.
//
// Includes all frozen presentation value contracts:
//   - primitives.hpp : checked bounds/math, LE wire I/O, Mix64, FNV-1a, SHA-256, UTF-8
//   - identity.hpp   : AssetGUID, AssetKey, EntityUUID, WorldKey, handles, time/substeps, FactKey
//   - tickets.hpp    : ContractError, FirstError/FirstErrorLatch, AsyncTicket, CommandReceipt
//   - catalog.hpp    : NPAC v1, NBL1, NPTR v1, NAT2, NSM1 v1, NEF1 v1, SPN1 enums & validators
//   - commands.hpp   : unified command table, batch limits (1024/256/64/2048), wire codec & writer
//
// Zero STL containers/strings/algorithms (ADR-0012). Standalone C++20.

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "primitives.hpp"
#include "identity.hpp"
#include "tickets.hpp"
#include "catalog.hpp"
#include "commands.hpp"

namespace nova::presentation::contract {

// ============================================================================
// Frozen Wire Enum Validators (Additive, Zero-ABI-Impact Helpers)
// ============================================================================

[[nodiscard]] constexpr bool IsValidRangeCheckStatus(RangeCheckStatus status) noexcept {
    return static_cast<uint8_t>(status) <= static_cast<uint8_t>(RangeCheckStatus::SizeOverflow);
}

[[nodiscard]] constexpr bool IsValidObjectKind(ObjectKind kind) noexcept {
    return kind != ObjectKind::Invalid &&
           static_cast<uint16_t>(kind) <= static_cast<uint16_t>(ObjectKind::SocketBinding);
}

[[nodiscard]] constexpr bool IsValidClockDomain(ClockDomain domain) noexcept {
    return static_cast<uint8_t>(domain) <= static_cast<uint8_t>(ClockDomain::InstanceLocal);
}

[[nodiscard]] constexpr bool IsValidContractError(ContractError err) noexcept {
    return static_cast<uint16_t>(err) <= static_cast<uint16_t>(ContractError::BufferTooSmall);
}

[[nodiscard]] constexpr bool IsValidErrorStage(ErrorStage stage) noexcept {
    return static_cast<uint8_t>(stage) <= static_cast<uint8_t>(ErrorStage::HotReload);
}

[[nodiscard]] constexpr bool IsValidRequestDomain(RequestDomain domain) noexcept {
    return static_cast<uint8_t>(domain) <= static_cast<uint8_t>(RequestDomain::ReadbackAsync);
}

[[nodiscard]] constexpr bool IsValidReceiptStatus(ReceiptStatus status) noexcept {
    return static_cast<uint8_t>(status) <= static_cast<uint8_t>(ReceiptStatus::Published);
}

[[nodiscard]] constexpr bool IsValidCatalogManagerType(CatalogManagerType type) noexcept {
    return static_cast<uint8_t>(type) <= static_cast<uint8_t>(CatalogManagerType::Blob);
}

[[nodiscard]] constexpr bool IsValidPrefabFieldType(PrefabFieldType type) noexcept {
    return static_cast<uint16_t>(type) >= static_cast<uint16_t>(PrefabFieldType::BoolU8) &&
           static_cast<uint16_t>(type) <= static_cast<uint16_t>(PrefabFieldType::AssetRef);
}

[[nodiscard]] constexpr bool IsValidPrefabRefDomain(PrefabRefDomain domain) noexcept {
    return domain == PrefabRefDomain::Internal || domain == PrefabRefDomain::ExternalScene;
}

[[nodiscard]] constexpr bool IsValidVfxQualityTier(VfxQualityTier tier) noexcept {
    return static_cast<uint8_t>(tier) <= static_cast<uint8_t>(VfxQualityTier::Minimal);
}

[[nodiscard]] constexpr bool IsValidVfxClockMode(VfxClockMode mode) noexcept {
    return mode == VfxClockMode::Visual || mode == VfxClockMode::UiUnscaled;
}

[[nodiscard]] constexpr bool IsValidVfxExecutionMode(VfxExecutionMode mode) noexcept {
    return static_cast<uint8_t>(mode) <= static_cast<uint8_t>(VfxExecutionMode::ForceGpu);
}

[[nodiscard]] constexpr bool IsValidVfxRecoveryPolicy(VfxRecoveryPolicy policy) noexcept {
    return static_cast<uint8_t>(policy) <= static_cast<uint8_t>(VfxRecoveryPolicy::Restartable);
}

[[nodiscard]] constexpr bool IsValidVfxSpace(VfxSpace space) noexcept {
    return space == VfxSpace::World || space == VfxSpace::Local;
}

[[nodiscard]] constexpr bool IsValidVfxOutputKind(VfxOutputKind kind) noexcept {
    return kind == VfxOutputKind::Quad || kind == VfxOutputKind::Trail;
}

[[nodiscard]] constexpr bool IsValidQuotaBucket(QuotaBucket bucket) noexcept {
    return static_cast<uint8_t>(bucket) <= static_cast<uint8_t>(QuotaBucket::Vfx);
}

[[nodiscard]] constexpr bool IsValidCommandFamily(CommandFamily family) noexcept {
    return family != CommandFamily::Invalid &&
           static_cast<uint16_t>(family) <= static_cast<uint16_t>(CommandFamily::Lifecycle);
}

[[nodiscard]] constexpr bool IsValidCommandOpCode(CommandOpCode op) noexcept {
    return FindCommandOp(op) != nullptr;
}

[[nodiscard]] constexpr bool IsValidTargetTag(TargetTag tag) noexcept {
    return static_cast<uint8_t>(tag) <= static_cast<uint8_t>(TargetTag::WindowSlot);
}

[[nodiscard]] constexpr bool IsValidParamScalarType(ParamScalarType type) noexcept {
    return static_cast<uint8_t>(type) <= static_cast<uint8_t>(ParamScalarType::Utf8Bytes);
}

[[nodiscard]] constexpr bool IsValidWorldObservationFlags(uint32_t flags) noexcept {
    return (flags & ~0x7u) == 0u;
}

// ============================================================================
// Cross-Header Frozen Protocol, Wire-Format & ABI Layout Invariants
// ============================================================================

static_assert(kPresentationProtocolMajor == 1u && kPresentationProtocolMinor == 0u);
static_assert(kPresentationProtocolVersion == 0x00010000u);
static_assert(kNpacMajorVersion == 1u && kNpacMinorVersion == 0u);
static_assert(kNptrVersion == 1u && kNsm1Version == 1u && kNef1Version == 1u && kNef1SourceSchema == 2u);
static_assert(kCommandProtocolMajor == 1u && kCommandProtocolMinor == 0u && kCommandProtocolDigest64 != 0u);

static_assert(kMagicNpac != 0u && kMagicNbl1 != 0u && kMagicNrg1 != 0u && kMagicNat2 != 0u &&
              kMagicNsm1 != 0u && kMagicNptr != 0u && kMagicNef1 != 0u && kMagicSpn1 != 0u &&
              kMagicCommandBatch != 0u);
static_assert(kMagicNpac != kMagicNbl1 && kMagicNpac != kMagicNat2 && kMagicNpac != kMagicNsm1 &&
              kMagicNpac != kMagicNptr && kMagicNpac != kMagicNef1 && kMagicNpac != kMagicCommandBatch);

// Frozen enum underlying ABI widths.
static_assert(sizeof(RangeCheckStatus) == 1u && std::is_same_v<std::underlying_type_t<RangeCheckStatus>, uint8_t>);
static_assert(sizeof(ClockDomain) == 1u && std::is_same_v<std::underlying_type_t<ClockDomain>, uint8_t>);
static_assert(sizeof(ErrorStage) == 1u && std::is_same_v<std::underlying_type_t<ErrorStage>, uint8_t>);
static_assert(sizeof(RequestDomain) == 1u && std::is_same_v<std::underlying_type_t<RequestDomain>, uint8_t>);
static_assert(sizeof(ReceiptStatus) == 1u && std::is_same_v<std::underlying_type_t<ReceiptStatus>, uint8_t>);
static_assert(sizeof(CatalogManagerType) == 1u && std::is_same_v<std::underlying_type_t<CatalogManagerType>, uint8_t>);
static_assert(sizeof(QuotaBucket) == 1u && std::is_same_v<std::underlying_type_t<QuotaBucket>, uint8_t>);
static_assert(sizeof(TargetTag) == 1u && std::is_same_v<std::underlying_type_t<TargetTag>, uint8_t>);
static_assert(sizeof(ParamScalarType) == 1u && std::is_same_v<std::underlying_type_t<ParamScalarType>, uint8_t>);
static_assert(sizeof(VfxQualityTier) == 1u && sizeof(VfxClockMode) == 1u && sizeof(VfxExecutionMode) == 1u &&
              sizeof(VfxRecoveryPolicy) == 1u && sizeof(VfxSpace) == 1u && sizeof(VfxOutputKind) == 1u);
static_assert(sizeof(ObjectKind) == 2u && std::is_same_v<std::underlying_type_t<ObjectKind>, uint16_t>);
static_assert(sizeof(ContractError) == 2u && std::is_same_v<std::underlying_type_t<ContractError>, uint16_t>);
static_assert(sizeof(CatalogKind) == 2u && std::is_same_v<std::underlying_type_t<CatalogKind>, uint16_t>);
static_assert(sizeof(PrefabFieldType) == 2u && std::is_same_v<std::underlying_type_t<PrefabFieldType>, uint16_t>);
static_assert(sizeof(CommandFamily) == 2u && std::is_same_v<std::underlying_type_t<CommandFamily>, uint16_t>);
static_assert(sizeof(CommandOpCode) == 2u && std::is_same_v<std::underlying_type_t<CommandOpCode>, uint16_t>);
static_assert(sizeof(PrefabRefDomain) == 4u && std::is_same_v<std::underlying_type_t<PrefabRefDomain>, uint32_t>);
static_assert(static_cast<uint16_t>(ContractError::Ok) == 0u &&
              static_cast<uint16_t>(ContractError::BufferTooSmall) == 28u);

// Cross-header frozen layout invariants verified at compile time.
static_assert(sizeof(Sha256Digest) == 32u && alignof(Sha256Digest) == 1u);
static_assert(sizeof(AssetGUID) == 8u && alignof(AssetGUID) == 8u);
static_assert(sizeof(AssetKey) == 16u && alignof(AssetKey) == 8u);
static_assert(sizeof(EntityUUID) == 16u && alignof(EntityUUID) == 8u);
static_assert(sizeof(WorldKey) == 8u && alignof(WorldKey) == 8u);
static_assert(sizeof(EntityHandle) == 8u && alignof(EntityHandle) == 8u);
static_assert(sizeof(EntityRef) == 16u && alignof(EntityRef) == 8u);
static_assert(sizeof(ComponentRef) == 32u && alignof(ComponentRef) == 8u);
static_assert(sizeof(PresentationHandle) == 32u && alignof(PresentationHandle) == 8u);
static_assert(sizeof(LocalTempRef) == 8u && alignof(LocalTempRef) == 4u);
static_assert(sizeof(FactKey) == 48u && alignof(FactKey) == 8u);
static_assert(sizeof(WorldObservation) == 80u && alignof(WorldObservation) == 8u);
static_assert(sizeof(DeviceAdvanceKey) == 48u && alignof(DeviceAdvanceKey) == 8u);
static_assert(sizeof(FirstError) == 40u && alignof(FirstError) == 8u);
static_assert(sizeof(FirstErrorLatch) == sizeof(FirstError));
static_assert(sizeof(ExecutionContextIdentity) == 48u && alignof(ExecutionContextIdentity) == 8u);
static_assert(sizeof(AsyncTicket) == 64u && alignof(AsyncTicket) == 8u);
static_assert(sizeof(MonotonicRequestAllocator) == 8u);
static_assert(sizeof(CommandReceipt) == 88u && alignof(CommandReceipt) == 8u);
static_assert(sizeof(NpacHeader) == 32u && sizeof(NpacHeader) == kNpacHeaderBytes);
static_assert(sizeof(NpacRecord) == 80u && sizeof(NpacRecord) == kNpacRecordBytes);
static_assert(sizeof(NptrSection) == 8u && sizeof(Nef1Section) == 8u);
static_assert(sizeof(NptrHeader) == 64u && sizeof(NptrHeader) == kNptrHeaderBytes);
static_assert(sizeof(NptrNode) == 64u && sizeof(NptrNode) == kNptrNodeBytes);
static_assert(sizeof(NptrComponent) == 40u && sizeof(NptrComponent) == kNptrComponentBytes);
static_assert(sizeof(NptrField) == 24u && sizeof(NptrField) == kNptrFieldBytes);
static_assert(sizeof(NptrRef) == 32u && sizeof(NptrRef) == kNptrRefBytes);
static_assert(sizeof(Nat2Header) == 20u && sizeof(Nat2Header) == kNat2HeaderBytes);
static_assert(sizeof(Nsm1Header) == 64u && sizeof(Nsm1Header) == kNsm1HeaderBytes);
static_assert(sizeof(Nef1Header) == 144u && sizeof(Nef1Header) == kNef1HeaderBytes);
static_assert(sizeof(CommandBatchHeader) == 80u && sizeof(CommandBatchHeader) == kCommandBatchHeaderBytes);
static_assert(sizeof(CommandRecordHeader) == 40u && sizeof(CommandRecordHeader) == kCommandRecordHeaderBytes);
static_assert(sizeof(ParamSliceHeader) == 20u && sizeof(ParamSliceHeader) == kParamSliceHeaderBytes);

// Value-type triviality & standard-layout ABI invariants across all contract subheaders.
static_assert(std::is_trivially_copyable_v<StepDivModResult> && std::is_standard_layout_v<StepDivModResult>);
static_assert(std::is_trivially_copyable_v<SubstepPlanResult> && std::is_standard_layout_v<SubstepPlanResult>);
static_assert(std::is_trivially_copyable_v<FirstErrorLatch> && std::is_standard_layout_v<FirstErrorLatch>);
static_assert(std::is_trivially_copyable_v<MonotonicRequestAllocator> &&
              std::is_standard_layout_v<MonotonicRequestAllocator>);
static_assert(std::is_trivially_copyable_v<NpacValidateOptions> && std::is_standard_layout_v<NpacValidateOptions>);
static_assert(std::is_trivially_copyable_v<NpacValidatedView> && std::is_standard_layout_v<NpacValidatedView>);
static_assert(std::is_trivially_copyable_v<NptrSection> && std::is_standard_layout_v<NptrSection>);
static_assert(std::is_trivially_copyable_v<Nef1Section> && std::is_standard_layout_v<Nef1Section>);
static_assert(std::is_trivially_copyable_v<BatchQuotaCounters> && std::is_standard_layout_v<BatchQuotaCounters>);
static_assert(std::is_trivially_destructible_v<Sha256Hasher>);
static_assert(std::is_trivially_destructible_v<CommandBatchWriter>);

// Frozen batch, catalog, and wire capacity limits.
static_assert(kMaxSceneOpsPerStep == 1024u);
static_assert(kMaxUiOpsPerStep == 256u);
static_assert(kMaxVfxOpsPerStep == 64u);
static_assert(kMaxTotalOpsPerBatch == 2048u);
static_assert(kMaxSceneOpsPerStep + kMaxUiOpsPerStep + kMaxVfxOpsPerStep <= kMaxTotalOpsPerBatch);
static_assert(kMaxInboundUiActionsPerStep == 32u && kMaxScriptPersistentFields == 16u);
static_assert(kMaxConfirmQueueSteps == 4u && kDefaultConfirmQueueEvents == 256u);
static_assert(kMaxBatchPayloadBytes == 256u * 1024u);
static_assert(kNbl1PrefixBytes == 4u && kNpacMaxRecords == 16384u && kNpacMaxEdges == 1048576u);
static_assert(kNat2MaxPages == 64u && kNat2MaxEntries == 4096u && kNsm1MaxRows == 4096u && kNef1MaxNodes == 16u);

namespace contract_invariants {

[[nodiscard]] constexpr bool VerifyContractUmbrellaInvariants() noexcept {
    // 1. Enum validator bounds.
    if (!IsValidRangeCheckStatus(RangeCheckStatus::SizeOverflow) ||
        IsValidRangeCheckStatus(static_cast<RangeCheckStatus>(99u)) ||
        IsValidObjectKind(ObjectKind::Invalid) || !IsValidObjectKind(ObjectKind::SocketBinding) ||
        IsValidObjectKind(static_cast<ObjectKind>(99u)) ||
        !IsValidClockDomain(ClockDomain::InstanceLocal) || IsValidClockDomain(static_cast<ClockDomain>(99u)) ||
        !IsValidContractError(ContractError::BufferTooSmall) ||
        IsValidContractError(static_cast<ContractError>(99u)) ||
        !IsValidErrorStage(ErrorStage::HotReload) || IsValidErrorStage(static_cast<ErrorStage>(99u)) ||
        !IsValidRequestDomain(RequestDomain::ReadbackAsync) ||
        IsValidRequestDomain(static_cast<RequestDomain>(99u)) ||
        !IsValidReceiptStatus(ReceiptStatus::Published) || IsValidReceiptStatus(static_cast<ReceiptStatus>(99u)) ||
        !IsValidCatalogManagerType(CatalogManagerType::Blob) ||
        IsValidCatalogManagerType(static_cast<CatalogManagerType>(99u)) ||
        IsValidPrefabFieldType(static_cast<PrefabFieldType>(0u)) || !IsValidPrefabFieldType(PrefabFieldType::AssetRef) ||
        !IsValidPrefabRefDomain(PrefabRefDomain::ExternalScene) ||
        IsValidPrefabRefDomain(static_cast<PrefabRefDomain>(2u)) ||
        !IsValidVfxQualityTier(VfxQualityTier::Minimal) || IsValidVfxQualityTier(static_cast<VfxQualityTier>(4u)) ||
        !IsValidVfxClockMode(VfxClockMode::UiUnscaled) || IsValidVfxClockMode(static_cast<VfxClockMode>(2u)) ||
        !IsValidVfxExecutionMode(VfxExecutionMode::ForceGpu) ||
        IsValidVfxExecutionMode(static_cast<VfxExecutionMode>(3u)) ||
        !IsValidVfxRecoveryPolicy(VfxRecoveryPolicy::Restartable) ||
        IsValidVfxRecoveryPolicy(static_cast<VfxRecoveryPolicy>(3u)) ||
        !IsValidVfxSpace(VfxSpace::Local) || IsValidVfxSpace(static_cast<VfxSpace>(2u)) ||
        !IsValidVfxOutputKind(VfxOutputKind::Trail) || IsValidVfxOutputKind(static_cast<VfxOutputKind>(2u)) ||
        !IsValidQuotaBucket(QuotaBucket::Vfx) || IsValidQuotaBucket(static_cast<QuotaBucket>(4u)) ||
        IsValidCommandFamily(CommandFamily::Invalid) || !IsValidCommandFamily(CommandFamily::Lifecycle) ||
        IsValidCommandFamily(static_cast<CommandFamily>(99u)) ||
        IsValidCommandOpCode(CommandOpCode::Invalid) || !IsValidCommandOpCode(CommandOpCode::VfxPlay) ||
        !IsValidTargetTag(TargetTag::WindowSlot) || IsValidTargetTag(static_cast<TargetTag>(99u)) ||
        !IsValidParamScalarType(ParamScalarType::Utf8Bytes) ||
        IsValidParamScalarType(static_cast<ParamScalarType>(99u)) ||
        !IsValidWorldObservationFlags(0x7u) || IsValidWorldObservationFlags(0x8u)) {
        return false;
    }

    // 2. AssetGUID & EntityUUID strict lowercase hex round-trip & zero/uppercase rejection.
    AssetGUID guid{};
    if (ParseAssetGuidHex("0000000000000000", 16u, guid) || ParseAssetGuidHex("0123456789ABCDEF", 16u, guid) ||
        !ParseAssetGuidHex("0123456789abcdef", 16u, guid) || guid.value != UINT64_C(0x0123456789ABCDEF)) {
        return false;
    }
    EntityUUID uuid{};
    if (ParseEntityUuidText("00000000-0000-0000-0000-000000000000", 36u, uuid) ||
        !ParseEntityUuidText("01234567-89ab-cdef-fedc-ba9876543210", 36u, uuid) || !uuid.IsValid()) {
        return false;
    }

    // 3. FirstErrorLatch immutability & MonotonicRequestAllocator overflow guard.
    FirstErrorLatch latch{};
    if (latch.TryLatch(FirstError{}) || latch.HasError()) {
        return false;
    }
    const FirstError err1 = FirstError::Make(ContractError::InvalidArgument, ErrorStage::WireDecode, 1u);
    const FirstError err2 = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::BatchEncode, 2u);
    if (!latch.TryLatch(err1) || latch.TryLatch(err2) || latch.First().code != ContractError::InvalidArgument) {
        return false;
    }
    MonotonicRequestAllocator seq{UINT64_MAX - 1u};
    uint64_t reqId = 0u;
    if (!seq.Next(reqId) || reqId != UINT64_MAX || seq.Next(reqId)) {
        return false;
    }

    // 4. Time quantization & substep accumulator invariants.
    if (!ComputeStepDivMod(1000u, 0u).overflow || ComputeStepDivMod(kNsPerSecond, 60u).quotient != 60u ||
        ComputeStepDivMod(kNsPerSecond + 1u, 60u).expiryStepDelta != 61u) {
        return false;
    }
    const SubstepPlanResult plan = ComputeLocalSubstepPlan(0u, 50u, 10u, 2u, 100u, 2u);
    if (!plan.backlogExceeded || plan.pendingBacklogSteps != 3u) {
        return false;
    }

    // 5. CatalogKind -> ManagerType / NBL1 envelope mapping parity.
    if (IsValidCatalogKind(0u) || IsValidCatalogKind(9u) ||
        MapCatalogKindToManagerType(CatalogKind::Invalid) != CatalogManagerType::Unknown ||
        RequiresNbl1Envelope(CatalogKind::TextureNrg1) || RequiresNbl1Envelope(CatalogKind::AtlasNat2) ||
        !RequiresNbl1Envelope(CatalogKind::SpriteMapNsm1) || !RequiresNbl1Envelope(CatalogKind::PrefabTreeNptr) ||
        !RequiresNbl1Envelope(CatalogKind::EffectNef1) || !RequiresNbl1Envelope(CatalogKind::SpineSpn1)) {
        return false;
    }

    // 6. Command operation table consistency & quota reservation atomicity.
    for (size_t i = 0u; i < kCommandOpTableCount; ++i) {
        const CommandOpDescriptor& d = kCommandOpTable[i];
        if (!IsValidCommandFamily(d.family) || !IsValidQuotaBucket(d.quota) || d.allowedDomainMask == 0u ||
            (d.allowedDomainMask & static_cast<uint8_t>(~kDomainMaskAll)) != 0u || FindCommandOp(d.opCode) != &d) {
            return false;
        }
    }
    BatchQuotaCounters counters{};
    counters.vfxOps = kMaxVfxOpsPerStep;
    uint32_t req = 0u;
    uint32_t avail = 0u;
    if (counters.TryReserve(QuotaBucket::Vfx, 40u, req, avail) != ContractError::OutOfCapacity ||
        req != kMaxVfxOpsPerStep + 1u || avail != kMaxVfxOpsPerStep || counters.totalOps != 0u) {
        return false;
    }

    // 7. AsyncTicket validation & CommandReceipt consistency fail-closed checks.
    ExecutionContextIdentity ctx{};
    ctx.session = 1u;
    ctx.world = WorldKey::Pack(1u, 1u);
    ctx.programVersion = 1u;
    ctx.leaseVersion = 2u;
    ctx.deviceGeneration = 3u;
    AsyncTicket ticket{};
    ticket.requestId = 1u;
    ticket.session = ctx.session;
    ticket.world = ctx.world;
    ticket.programVersion = ctx.programVersion;
    ticket.targetLeaseVersion = ctx.leaseVersion;
    ticket.flags = AsyncTicket::kFlagRequiresDeviceGen;
    ticket.deviceGeneration = ctx.deviceGeneration;
    if (ticket.ValidateAgainst(ctx, UINT32_MAX, 0u, 0u) != ContractError::Ok) {
        return false;
    }
    ticket.deviceGeneration = 2u;
    if (ticket.ValidateAgainst(ctx, UINT32_MAX, 0u, 0u) != ContractError::DeviceLost) {
        return false;
    }

    CommandReceipt badReceipt{};
    badReceipt.requestId = 1u;
    badReceipt.session = ctx.session;
    badReceipt.world = ctx.world;
    badReceipt.status = ReceiptStatus::Failed;
    badReceipt.errorCode = ContractError::Ok;
    if (badReceipt.IsConsistent()) {
        return false;
    }
    return true;
}

static_assert(VerifyContractUmbrellaInvariants());

} // namespace contract_invariants

} // namespace nova::presentation::contract
