// P01 Presentation Common Protocol - Unit, Exact-Spec-Vector & Malformed-Vector Tests.
// Strictly zero STL containers/strings/algorithms (ADR-0012).

#include "contract/contract.hpp"

#include <stdio.h>
#include <stdlib.h>

extern int p01_standalone_primitives_ok() noexcept;
extern int p01_standalone_identity_ok() noexcept;
extern int p01_standalone_tickets_ok() noexcept;
extern int p01_standalone_catalog_ok() noexcept;
extern int p01_standalone_commands_ok() noexcept;
extern int p01_standalone_contract_ok() noexcept;

namespace p01_interop_check {
int VerifyFoundationInterop() noexcept;
}

namespace {

using namespace nova::presentation::contract;

int g_checks = 0;
int g_failures = 0;

void Check(bool cond, const char* expr, int line) noexcept {
    ++g_checks;
    if (!cond) {
        ++g_failures;
        fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
    }
}

#define CHECK(expr) Check((expr), #expr, __LINE__)

void PrintDigest(const char* label, const Sha256Digest& d) noexcept {
    char hex[kSha256HexChars + 1u]{};
    FormatSha256Hex(d, hex);
    printf("  %s: %s\n", label, hex);
}

// ============================================================================
// 1. AssetGUID, EntityUUID, PrefabTree Mix64 v1 UUID Derivation & Handles
// ============================================================================

void TestIdentityAndHandles() noexcept {
    printf("[P01] TestIdentityAndHandles...\n");

    // Non-zero AssetGUID & strict 16-char lowercase hex parsing
    AssetGUID g0{};
    CHECK(!g0.IsValid());
    CHECK(!ParseAssetGuidHex("0000000000000000", 16u, g0)); // zero rejected
    CHECK(!ParseAssetGuidHex("002000000000000A", 16u, g0)); // uppercase rejected
    CHECK(!ParseAssetGuidHex("002000000000000", 15u, g0));  // too short
    CHECK(!ParseAssetGuidHex("00200000000000001", 17u, g0)); // too long
    CHECK(!ParseAssetGuidHex("0x20000000000001", 16u, g0));  // 'x' invalid
    CHECK(!ParseAssetGuidHex(nullptr, 16u, g0));

    AssetGUID gRed{};
    AssetGUID gGreen{};
    CHECK(ParseAssetGuidHex("0020000000000000", 16u, gRed));
    CHECK(ParseAssetGuidHex("0020000000000001", 16u, gGreen));
    CHECK(gRed.IsValid() && gGreen.IsValid());
    CHECK(gRed != gGreen);
    CHECK(gRed < gGreen);
    CHECK(gRed.HighWord() == 0x00200000u && gRed.LowWord() == 0u);
    CHECK(gGreen.HighWord() == 0x00200000u && gGreen.LowWord() == 1u);
    // Same high word (2097152) from asset-catalog.md §5
    CHECK(AssetGUID::FromHiLo(2097152u, 0u) == gRed);
    CHECK(AssetGUID::FromHiLo(2097152u, 1u) == gGreen);

    // Same low word, different high word (P07.a anti-truncation check)
    const AssetGUID gHi1 = AssetGUID::FromHiLo(1u, 1u);
    const AssetGUID gHi2 = AssetGUID::FromHiLo(2u, 1u);
    CHECK(gHi1 != gHi2);
    CHECK(gHi1.LowWord() == gHi2.LowWord());
    CHECK(gHi1.HighWord() != gHi2.HighWord());

    char guidBuf[kAssetGuidHexChars + 1u]{};
    FormatAssetGuidHex(gGreen, guidBuf);
    CHECK(strcmp(guidBuf, "0020000000000001") == 0);

    // EntityUUID parse/format & zero rejection
    EntityUUID u0{};
    CHECK(!u0.IsValid());
    CHECK(!ParseEntityUuidText("00000000-0000-0000-0000-000000000000", 36u, u0));
    CHECK(!ParseEntityUuidText("00000000-0000-0000-0000-00000000000A", 36u, u0));
    EntityUUID uNode9{};
    CHECK(ParseEntityUuidText("00000000-0000-0000-0000-000000000009", 36u, uNode9));
    CHECK(uNode9.IsValid() && uNode9.high == 0u && uNode9.low == 9u);
    char uuidBuf[kEntityUuidTextChars + 1u]{};
    FormatEntityUuidText(uNode9, uuidBuf);
    CHECK(strcmp(uuidBuf, "00000000-0000-0000-0000-000000000009") == 0);

    // Exact PrefabTree Mix64 v1 UUID derivation vectors from components.md lines 209-216!
    AssetGUID rootAsset{};
    CHECK(ParseAssetGuidHex("0020000000000002", 16u, rootAsset));
    const EntityUUID node1{0u, 1u};
    const EntityUUID site2{0u, 2u};
    const EntityUUID site3{0u, 3u};
    const EntityUUID node9{0u, 9u};

    const EntityUUID d41Root = DerivePrefabEntityUuid(7u, 41u, rootAsset, nullptr, 0u, node1);
    const EntityUUID d41Left = DerivePrefabEntityUuid(7u, 41u, rootAsset, &site2, 1u, node9);
    const EntityUUID d41Right = DerivePrefabEntityUuid(7u, 41u, rootAsset, &site3, 1u, node9);
    const EntityUUID d42Right = DerivePrefabEntityUuid(7u, 42u, rootAsset, &site3, 1u, node9);

    CHECK(d41Root.high == UINT64_C(0x06577ce0bf6aa292) && d41Root.low == UINT64_C(0xad0bdf9483ac0e61));
    CHECK(d41Left.high == UINT64_C(0x68d3c2ea50d622fb) && d41Left.low == UINT64_C(0x84f9edaa20dbf365));
    CHECK(d41Right.high == UINT64_C(0x74febb0f231c2ece) && d41Right.low == UINT64_C(0x16398d6dd56676d1));
    CHECK(d42Right.high == UINT64_C(0x52c579ef3b6fba7e) && d42Right.low == UINT64_C(0xffa963a1717dd05a));

    // WorldKey + slot + gen handles
    const WorldKey wA = WorldKey::Pack(1u, 1u);
    const WorldKey wB = WorldKey::Pack(2u, 1u);
    CHECK(wA.IsValid() && wB.IsValid() && wA != wB);
    CHECK(!WorldKey::Pack(0u, 1u).IsValid());
    CHECK(!WorldKey::Pack(1u, 0u).IsValid());
    CHECK(!WorldKey::Pack(1u, kMaxWorldGeneration + 1u).IsValid());

    const EntityHandle eh = EntityHandle::Pack(5u, 3u, 1u);
    CHECK(eh.IsValid() && eh.Index() == 5u && eh.Generation() == 3u && eh.TypeTag() == 1u);
    CHECK(!EntityHandle::Pack(5u, 0u, 1u).IsValid());
    CHECK(!EntityHandle::Pack(5u, 1u, 0u).IsValid());
    CHECK(!EntityHandle::Pack(5u, EntityHandle::kMaxGeneration + 1u, 1u).IsValid());

    const ComponentRef compRef{EntityRef{wA, eh}, UINT64_C(0x41), 5u, 3u};
    CHECK(compRef.IsValid() && compRef.MatchesWorld(wA) && !compRef.MatchesWorld(wB));

    const PresentationHandle ph{100u, wA, 5u, 3u, 7u, ObjectKind::EffectInstance, 0u};
    CHECK(ph.IsValid());
    CHECK(ph.MatchesSessionAndWorld(100u, wA));
    CHECK(!ph.MatchesSessionAndWorld(101u, wA));
    CHECK(!ph.MatchesSessionAndWorld(100u, wB));
    CHECK(ph.MatchesPlay(7u) && !ph.MatchesPlay(8u));

    // Exact integer step divmod (effect-cook.md §3.2): 12.5 ms @ 120 Hz => q=1, r=500,000,000 (0.5 step fraction)
    const StepDivModResult dm1 = ComputeStepDivMod(12500000u, 120u);
    CHECK(!dm1.overflow && dm1.quotient == 1u && dm1.remainder == 500000000u && dm1.expiryStepDelta == 2u);
    const StepDivModResult dm2 = ComputeStepDivMod(262500000u, 120u);
    CHECK(!dm2.overflow && dm2.quotient == 31u && dm2.remainder == 500000000u && dm2.expiryStepDelta == 32u);
    const StepDivModResult dmZeroHz = ComputeStepDivMod(1000u, 0u);
    CHECK(dmZeroHz.overflow);

    // Local substep accumulator (time-events.md §6 frame 6 & 7: u = 1/128s, UI h = u, M = 4)
    const uint64_t uNs = 1000000u; // exact scaled unit
    const SubstepPlanResult f6 = ComputeLocalSubstepPlan(0u, 8u * uNs, uNs, 4u, 12u, 8u);
    CHECK(!f6.overflow && !f6.backlogExceeded);
    CHECK(f6.executedSteps == 4u && f6.firstStep == 13u && f6.lastStep == 16u);
    CHECK(f6.newRemainderNs == 4u * uNs && f6.pendingBacklogSteps == 4u);
    const SubstepPlanResult f7 = ComputeLocalSubstepPlan(f6.newRemainderNs, 1u * uNs, uNs, 4u, f6.lastStep, 8u);
    CHECK(f7.executedSteps == 4u && f7.firstStep == 17u && f7.lastStep == 20u && f7.newRemainderNs == 1u * uNs);

    // FactKey strict total order
    const FactKey fk1{1u, wA, 10u, 1u, 0u, 0u, 1u, 0u, 0u};
    const FactKey fk2{1u, wA, 10u, 1u, 0u, 1u, 1u, 0u, 0u};
    CHECK(fk1.IsValid() && fk1.Before(fk2) && !fk2.Before(fk1));
    CHECK(!fk1.Before(fk1));
    CHECK(!FactKey{}.IsValid());
    // Verify tie-break precedence across all 9 FactKey fields:
    // (session, world, tick, phase, producerOrder, sourceKey, ordinal, channel, subIndex)
    const FactKey fkBase{2u, wA, 10u, 100u, 5u, 1u, 3u, 4u, 7u};
    FactKey fkHigher = fkBase; fkHigher.session = 3u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.world = wB; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.tick = 11u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.phase = 4u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.producerOrder = 6u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.sourceKey = 101u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.ordinal = 2u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.channel = 5u; CHECK(fkBase.Before(fkHigher));
    fkHigher = fkBase; fkHigher.subIndex = 8u; CHECK(fkBase.Before(fkHigher));

    // Round 7 invariants: primitives (atomic ParseSha256Hex, -0.0 canonicalization, UTF-8 bounds)
    {
        Sha256Digest sentinel{};
        for (size_t i = 0u; i < kSha256Bytes; ++i) {
            sentinel.bytes[i] = static_cast<uint8_t>(0xA0u + i);
        }
        Sha256Digest target = sentinel;
        // Bad char at final byte must NOT partially overwrite target (R7 atomic ParseSha256Hex).
        const char badTailHex[65] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdeG";
        CHECK(!ParseSha256Hex(badTailHex, 64u, target));
        CHECK(target == sentinel);
        CHECK(!ParseSha256Hex(nullptr, 64u, target) && target == sentinel);
        CHECK(!ParseSha256Hex("0123", 4u, target) && target == sentinel);

        // -0.0f / -0.0 canonicalization and IEEE-754 finite checks
        const float negZeroF = BitsToF32(0x80000000u);
        const double negZeroD = BitsToF64(UINT64_C(0x8000000000000000));
        CHECK(F32ToBits(CanonicalizeF32(negZeroF)) == 0u);
        CHECK(F64ToBits(CanonicalizeF64(negZeroD)) == 0u);
        uint8_t f32Wire[4]{};
        uint8_t f64Wire[8]{};
        WriteLeF32(f32Wire, negZeroF);
        WriteLeF64(f64Wire, negZeroD);
        CHECK(ReadLe32(f32Wire) == 0u && ReadLe64(f64Wire) == 0u);
        CHECK(!IsFiniteF32(BitsToF32(0x7FC00000u)) && !IsFiniteF32(BitsToF32(0x7F800000u)) &&
              !IsFiniteF32(BitsToF32(0xFF800000u)));
        CHECK(!IsFiniteF64(BitsToF64(UINT64_C(0x7FF8000000000000))) &&
              !IsFiniteF64(BitsToF64(UINT64_C(0x7FF0000000000000))));

        // UTF-8 validator: valid ASCII + 2/3/4-byte vs overlongs, surrogates, >U+10FFFF, truncated
        const uint8_t utf8Valid[] = {'A', 0xC3u, 0xA9u, 0xE4u, 0xB8u, 0xADu, 0xF0u, 0x9Fu, 0x98u, 0x80u};
        CHECK(IsValidUtf8(utf8Valid, sizeof(utf8Valid)));
        CHECK(IsValidUtf8(nullptr, 0u));
        CHECK(!IsValidUtf8(nullptr, 1u));
        const uint8_t utf8Overlong2[2] = {0xC0u, 0xAFu};
        const uint8_t utf8Overlong3[3] = {0xE0u, 0x80u, 0xAFu};
        const uint8_t utf8Surrogate[3] = {0xEDu, 0xA0u, 0x80u};
        const uint8_t utf8AboveMax[4] = {0xF4u, 0x90u, 0x80u, 0x80u};
        const uint8_t utf8Truncated[2] = {0xE4u, 0xB8u};
        CHECK(!IsValidUtf8(utf8Overlong2, sizeof(utf8Overlong2)));
        CHECK(!IsValidUtf8(utf8Overlong3, sizeof(utf8Overlong3)));
        CHECK(!IsValidUtf8(utf8Surrogate, sizeof(utf8Surrogate)));
        CHECK(!IsValidUtf8(utf8AboveMax, sizeof(utf8AboveMax)));
        CHECK(!IsValidUtf8(utf8Truncated, sizeof(utf8Truncated)));
    }

    // Round 7 invariants: identity (ComputeLocalSubstepPlan overflow purity, ComputeStepDivMod bounds,
    // AssetKey reserved, PresentationHandle/DeviceAdvanceKey invalidation, DerivePrefabEntityUuid non-zero)
    {
        // Step-counter overflow must set overflow=true and leave executedSteps/newRemainderNs/steps cleanly 0!
        const SubstepPlanResult ovLast = ComputeLocalSubstepPlan(0u, 2u * uNs, uNs, 4u, UINT64_MAX, 8u);
        CHECK(ovLast.overflow && ovLast.executedSteps == 0u && ovLast.newRemainderNs == 0u &&
              ovLast.firstStep == 0u && ovLast.lastStep == 0u);
        const SubstepPlanResult ovSpan = ComputeLocalSubstepPlan(0u, 3u * uNs, uNs, 4u, UINT64_MAX - 1u, 8u);
        CHECK(ovSpan.overflow && ovSpan.executedSteps == 0u && ovSpan.newRemainderNs == 0u &&
              ovSpan.firstStep == 0u && ovSpan.lastStep == 0u);
        // Zero duration or maxSubsteps -> overflow
        CHECK(ComputeLocalSubstepPlan(0u, uNs, 0u, 4u, 0u, 8u).overflow);
        CHECK(ComputeLocalSubstepPlan(0u, uNs, uNs, 0u, 0u, 8u).overflow);
        // prevRemainderNs + scaledDeltaNs u64 overflow
        CHECK(ComputeLocalSubstepPlan(UINT64_MAX, 1u, uNs, 4u, 0u, 8u).overflow);
        // Backlog cap exceeded
        const SubstepPlanResult bl = ComputeLocalSubstepPlan(0u, 10u * uNs, uNs, 2u, 5u, 4u);
        CHECK(bl.backlogExceeded && !bl.overflow && bl.pendingBacklogSteps == 8u && bl.executedSteps == 0u);
        // Zero due steps preserves remainder cleanly
        const SubstepPlanResult zeroDue = ComputeLocalSubstepPlan(100u, 200u, uNs, 4u, 9u, 8u);
        CHECK(!zeroDue.overflow && !zeroDue.backlogExceeded && zeroDue.executedSteps == 0u &&
              zeroDue.newRemainderNs == 300u && zeroDue.firstStep == 0u && zeroDue.lastStep == 0u);

        // ComputeStepDivMod overflow & exact multiple boundaries
        CHECK(ComputeStepDivMod(UINT64_MAX, 2u).overflow);
        const StepDivModResult dmExact = ComputeStepDivMod(kNsPerSecond, 60u);
        CHECK(!dmExact.overflow && dmExact.quotient == 60u && dmExact.remainder == 0u &&
              dmExact.expiryStepDelta == 60u);

        // DerivePrefabEntityUuid never emits null sentinel even on all-zero inputs
        const EntityUUID zeroDerived = DerivePrefabEntityUuid(0u, 0u, AssetGUID{0u}, nullptr, 0u, EntityUUID{0u, 0u});
        CHECK(zeroDerived.IsValid());

        // AssetKey reserved guard & strict ordering
        const AssetKey ak1{gRed, 0u, 0u};
        const AssetKey ak2{gRed, 1u, 0u};
        const AssetKey akBadRes{gRed, 0u, 1u};
        CHECK(ak1.IsValid() && ak2.IsValid() && !akBadRes.IsValid());
        CHECK(ak1.Before(ak2) && !ak2.Before(ak1) && !ak1.Before(ak1));

        // PresentationHandle reserved/slot/kind invariants
        PresentationHandle phBad = ph; phBad.reserved = 1u; CHECK(!phBad.IsValid());
        phBad = ph; phBad.slot = UINT32_MAX; CHECK(!phBad.IsValid());
        phBad = ph; phBad.kind = ObjectKind::Invalid; CHECK(!phBad.IsValid());
        phBad = ph; phBad.playGeneration = 0u; CHECK(phBad.IsValid() && !phBad.MatchesPlay(0u));

        // DeviceAdvanceKey invariants
        DeviceAdvanceKey dak{1u, wA, 0u, 1u, 1u, 0u, 5u, 10u};
        CHECK(dak.IsValid());
        DeviceAdvanceKey dakBad = dak; dakBad.firstStep = 11u; CHECK(!dakBad.IsValid());
        dakBad = dak; dakBad.deviceGeneration = 0u; CHECK(!dakBad.IsValid());
        dakBad = dak; dakBad.instanceSlot = UINT32_MAX; CHECK(!dakBad.IsValid());
        dakBad = dak; dakBad.instanceGeneration = 0u; CHECK(!dakBad.IsValid());
        dakBad = dak; dakBad.playGeneration = 0u; CHECK(!dakBad.IsValid());
    }
}

// ============================================================================
// 2. Async Tickets, Receipts & Immutable First-Error Latch
// ============================================================================

void TestTicketsReceiptsAndLatch() noexcept {
    printf("[P01] TestTicketsReceiptsAndLatch...\n");

    MonotonicRequestAllocator alloc{};
    uint64_t r1 = 0u;
    uint64_t r2 = 0u;
    CHECK(alloc.Next(r1) && r1 == 1u);
    CHECK(alloc.Next(r2) && r2 == 2u);
    MonotonicRequestAllocator maxAlloc{UINT64_MAX};
    uint64_t rOverflow = 0u;
    CHECK(!maxAlloc.Next(rOverflow)); // Never wraps

    const WorldKey wA = WorldKey::Pack(1u, 1u);
    const WorldKey wB = WorldKey::Pack(2u, 1u);
    const ExecutionContextIdentity live{10u, wA, 5u, 0u, 100u, 200u, 300u};
    CHECK(live.IsValid());

    AsyncTicket t{};
    t.requestId = r1;
    t.session = 10u;
    t.world = wA;
    t.programVersion = 5u;
    t.targetSlot = 7u;
    t.targetGeneration = 3u;
    t.domain = RequestDomain::ReadbackAsync;
    t.flags = AsyncTicket::kFlagRequiresDeviceGen;
    t.sourceAssetVersion = 42u;
    t.targetLeaseVersion = 200u;
    t.deviceGeneration = 300u;
    CHECK(t.IsValid());
    CHECK(t.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::Ok);

    // Round 7 AsyncTicket::IsValid() invariants: unknown flags, invalid domain, targeted zero gen,
    // requiresDeviceGen with deviceGen==0, non-zero reserved, and untargeted slot valid with gen==0.
    {
        AsyncTicket bad = t;
        bad.flags = static_cast<uint8_t>(AsyncTicket::kFlagRequiresDeviceGen | 0x04u);
        CHECK(!bad.IsValid() && bad.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::InvalidHandle);

        bad = t;
        bad.domain = static_cast<RequestDomain>(5u);
        CHECK(!bad.IsValid() && bad.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::InvalidHandle);

        bad = t;
        bad.targetGeneration = 0u; // targetSlot != UINT32_MAX requires non-zero generation
        CHECK(!bad.IsValid() && bad.ValidateAgainst(live, 7u, 0u, 42u) == ContractError::InvalidHandle);

        bad = t;
        bad.deviceGeneration = 0u; // kFlagRequiresDeviceGen requires deviceGeneration != 0
        CHECK(!bad.IsValid() && bad.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::InvalidHandle);

        bad = t;
        bad.reserved = 1u;
        CHECK(!bad.IsValid() && bad.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::InvalidHandle);

        // Untargeted ticket (targetSlot == UINT32_MAX, targetGeneration == 0) is valid
        AsyncTicket untargeted = t;
        untargeted.targetSlot = UINT32_MAX;
        untargeted.targetGeneration = 0u;
        untargeted.flags = 0u;
        untargeted.deviceGeneration = 0u;
        CHECK(untargeted.IsValid());
        CHECK(untargeted.ValidateAgainst(live, UINT32_MAX, 0u, 42u) == ContractError::Ok);
        // Untargeted ticket validated against a concrete expected target slot -> StaleLease
        CHECK(untargeted.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::StaleLease);

        // Non-zero deviceGeneration is checked even when kFlagRequiresDeviceGen is clear
        AsyncTicket devImplicit = t;
        devImplicit.flags = 0u;
        devImplicit.deviceGeneration = 299u;
        CHECK(devImplicit.IsValid());
        CHECK(devImplicit.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::DeviceLost);
    }

    // Stale/mismatch rejections
    ExecutionContextIdentity otherSession = live;
    otherSession.session = 11u;
    CHECK(t.ValidateAgainst(otherSession, 7u, 3u, 42u) == ContractError::CrossContext);

    ExecutionContextIdentity otherWorld = live;
    otherWorld.world = wB;
    CHECK(t.ValidateAgainst(otherWorld, 7u, 3u, 42u) == ContractError::CrossContext);

    ExecutionContextIdentity otherProg = live;
    otherProg.programVersion = 6u;
    CHECK(t.ValidateAgainst(otherProg, 7u, 3u, 42u) == ContractError::VersionMismatch);

    ExecutionContextIdentity otherLease = live;
    otherLease.leaseVersion = 201u;
    CHECK(t.ValidateAgainst(otherLease, 7u, 3u, 42u) == ContractError::StaleLease);
    CHECK(t.ValidateAgainst(live, 7u, 4u, 42u) == ContractError::StaleLease); // slot reused gen 4
    CHECK(t.ValidateAgainst(live, 7u, 3u, 43u) == ContractError::StaleLease); // asset version changed

    ExecutionContextIdentity devLost = live;
    devLost.deviceGeneration = 301u;
    CHECK(t.ValidateAgainst(devLost, 7u, 3u, 42u) == ContractError::DeviceLost);

    t.flags |= AsyncTicket::kFlagCanceled;
    CHECK(t.ValidateAgainst(live, 7u, 3u, 42u) == ContractError::Canceled);

    // Receipt consistency: staged/pending/failed/canceled/stale MUST NOT expose a live handle
    const PresentationHandle liveHandle{10u, wA, 7u, 3u, 1u, ObjectKind::EffectInstance, 0u};
    CommandReceipt rStaged{};
    rStaged.requestId = r1;
    rStaged.session = 10u;
    rStaged.world = wA;
    rStaged.programVersion = 5u;
    rStaged.status = ReceiptStatus::Staged;
    CHECK(rStaged.IsConsistent() && !rStaged.HasLiveResultHandle() && !rStaged.IsTerminal());
    rStaged.resultHandle = liveHandle;
    CHECK(!rStaged.IsConsistent()); // Forbidden: staged ticket leaking live handle!

    // Round 7 CommandReceipt::IsConsistent() invariants: reserved, enum bounds, cross-context handle, Failed/Ready errors
    {
        CommandReceipt rCheck = rStaged;
        rCheck.resultHandle = PresentationHandle{};
        rCheck.status = ReceiptStatus::PendingResources;
        CHECK(rCheck.IsConsistent() && !rCheck.IsTerminal());
        rCheck.resultHandle = liveHandle;
        CHECK(!rCheck.IsConsistent());

        rCheck.resultHandle = PresentationHandle{};
        rCheck.status = ReceiptStatus::Failed;
        rCheck.errorCode = ContractError::Ok;
        CHECK(!rCheck.IsConsistent()); // Failed requires non-Ok errorCode
        rCheck.errorCode = ContractError::OutOfCapacity;
        CHECK(rCheck.IsConsistent() && rCheck.IsTerminal() && !rCheck.HasLiveResultHandle());
        rCheck.resultHandle = liveHandle;
        CHECK(!rCheck.IsConsistent()); // Failed must not expose live handle

        rCheck.resultHandle = PresentationHandle{};
        rCheck.errorCode = ContractError::Ok;
        rCheck.status = ReceiptStatus::Canceled;
        CHECK(rCheck.IsConsistent() && rCheck.IsTerminal());
        rCheck.resultHandle = liveHandle;
        CHECK(!rCheck.IsConsistent());

        rCheck.resultHandle = PresentationHandle{};
        rCheck.status = ReceiptStatus::Stale;
        CHECK(rCheck.IsConsistent() && rCheck.IsTerminal());
        rCheck.resultHandle = liveHandle;
        CHECK(!rCheck.IsConsistent());

        // Non-zero reserved, out-of-range status, out-of-range domain
        CommandReceipt rBadMeta = rStaged;
        rBadMeta.resultHandle = PresentationHandle{};
        rBadMeta.reserved = 1u;
        CHECK(!rBadMeta.IsConsistent());
        rBadMeta.reserved = 0u;
        rBadMeta.status = static_cast<ReceiptStatus>(8u);
        CHECK(!rBadMeta.IsConsistent());
        rBadMeta.status = ReceiptStatus::Staged;
        rBadMeta.domain = static_cast<RequestDomain>(5u);
        CHECK(!rBadMeta.IsConsistent());

        // None status with non-zero requestId or live handle is inconsistent
        CommandReceipt rBadNone{};
        rBadNone.requestId = 1u;
        CHECK(!rBadNone.IsConsistent());
    }

    CommandReceipt rReady{};
    rReady.requestId = r1;
    rReady.session = 10u;
    rReady.world = wA;
    rReady.programVersion = 5u;
    rReady.status = ReceiptStatus::Ready;
    rReady.resultHandle = liveHandle;
    CHECK(rReady.IsConsistent() && rReady.HasLiveResultHandle() && rReady.IsTerminal());

    // Ready/Published with non-Ok errorCode or cross-session / cross-world resultHandle MUST fail IsConsistent()!
    {
        CommandReceipt rBadErr = rReady;
        rBadErr.errorCode = ContractError::InvalidState;
        CHECK(!rBadErr.IsConsistent());

        CommandReceipt rCrossWorld = rReady;
        rCrossWorld.resultHandle.world = wB;
        CHECK(!rCrossWorld.IsConsistent());

        CommandReceipt rCrossSession = rReady;
        rCrossSession.resultHandle.session = 11u;
        CHECK(!rCrossSession.IsConsistent());

        CommandReceipt rPub = rReady;
        rPub.status = ReceiptStatus::Published;
        CHECK(rPub.IsConsistent() && rPub.HasLiveResultHandle() && rPub.IsTerminal());
    }

    // First-error latch never overwrites the first error with a later overflow; ignores Ok; Reset clears
    FirstErrorLatch latch{};
    CHECK(!latch.HasError());
    CHECK(!latch.TryLatch(FirstError::Make(ContractError::Ok, ErrorStage::BatchEncode)));
    CHECK(!latch.HasError());
    const FirstError e1 = FirstError::Make(ContractError::InvalidArgument, ErrorStage::BatchEncode, 1u, 0u, 80u);
    const FirstError e2 = FirstError::Make(ContractError::OutOfCapacity, ErrorStage::BatchEncode, 65u, 64u, 2600u, 0u,
                                           0u, 65u, 64u);
    CHECK(latch.TryLatch(e1));
    CHECK(!latch.TryLatch(e2));
    CHECK(latch.First() == e1);
    CHECK(latch.First().opIndex == 1u);
    latch.Reset();
    CHECK(!latch.HasError() && latch.First().IsOk());
    CHECK(latch.TryLatch(e2) && latch.First() == e2);
}

// ============================================================================
// 3. Exact Spec Vector #1: NPAC v1 (Empty 32B + 200B Red/Green + 7-Entry Closure)
// ============================================================================

void TestNpacCatalogVectors() noexcept {
    printf("[P01] TestNpacCatalogVectors...\n");

    // 3a. Explicit empty 32B NPAC catalog (P00.a catalog_empty.json)
    NpacHeader emptyHdr{};
    uint8_t emptyWire[kNpacHeaderBytes]{};
    EncodeNpacHeader(emptyHdr, emptyWire);
    const Sha256Digest emptySha = Sha256Compute(emptyWire, sizeof(emptyWire));
    PrintDigest("NPAC empty 32B SHA-256", emptySha);
    Sha256Digest expectedEmptySha{};
    CHECK(ParseSha256Hex("a59dd15094e5085e1ab7aefb492ddc9f8c18be2b76d53a441b002f980e2dcfd7", 64u, expectedEmptySha));
    CHECK(emptySha == expectedEmptySha);

    NpacValidatedView emptyView{};
    FirstError err{};
    NpacValidateOptions strictOpts{};
    CHECK(!ValidateNpacCatalog(emptyWire, sizeof(emptyWire), strictOpts, emptyView, err)); // rejected unless allowEmpty
    NpacValidateOptions allowEmptyOpts{};
    allowEmptyOpts.allowEmpty = true;
    allowEmptyOpts.verifyPayloadSize = true;
    allowEmptyOpts.totalPayloadBytes = 0u;
    CHECK(ValidateNpacCatalog(emptyWire, sizeof(emptyWire), allowEmptyOpts, emptyView, err));

    // 3b. Exact 200-byte NPAC v1 two-texture vector (asset-catalog.md §5)
    const uint8_t redNrg1[12] = {0x4eu, 0x52u, 0x47u, 0x31u, 0x01u, 0x00u, 0x01u, 0x00u, 0xffu, 0x00u, 0x00u, 0xffu};
    const uint8_t grnNrg1[12] = {0x4eu, 0x52u, 0x47u, 0x31u, 0x01u, 0x00u, 0x01u, 0x00u, 0x00u, 0xffu, 0x00u, 0xffu};
    const Sha256Digest redSha = Sha256Compute(redNrg1, 12u);
    const Sha256Digest grnSha = Sha256Compute(grnNrg1, 12u);

    Sha256Digest expRedSha{};
    Sha256Digest expGrnSha{};
    CHECK(ParseSha256Hex("09a24d75b62b40d60002e22bbdde901065ddf2e6c27b4a127d01762a0d4832bb", 64u, expRedSha));
    CHECK(ParseSha256Hex("108708a5ae37759eb602f44816c29c679fc430816b6b3cb67d9929de38a1c4d7", 64u, expGrnSha));
    CHECK(redSha == expRedSha);
    CHECK(grnSha == expGrnSha);

    uint8_t npac200[200]{};
    NpacHeader h2{};
    h2.recordCount = 2u;
    h2.edgeCount = 0u;
    h2.rootCount = 2u;
    EncodeNpacHeader(h2, npac200);

    NpacRecord r0{};
    r0.guid = AssetGUID::FromHiLo(2097152u, 0u);
    r0.variant = 0u;
    r0.kind = CatalogKind::TextureNrg1;
    r0.bodyVersion = 1u;
    r0.contentVersion = 1u;
    r0.payloadOffset = 0u;
    r0.payloadBytes = 12u;
    r0.sha256 = redSha;
    EncodeNpacRecord(r0, npac200 + 32u);

    NpacRecord r1 = r0;
    r1.guid = AssetGUID::FromHiLo(2097152u, 1u);
    r1.payloadOffset = 12u;
    r1.sha256 = grnSha;
    EncodeNpacRecord(r1, npac200 + 112u);

    WriteLe32(npac200 + 192u, 0u);
    WriteLe32(npac200 + 196u, 1u);

    const Sha256Digest catSha = Sha256Compute(npac200, sizeof(npac200));
    PrintDigest("NPAC 200B SHA-256", catSha);
    Sha256Digest expCatSha{};
    CHECK(ParseSha256Hex("78eab86d7b1ea87256eecbfa020ccb7c06aa161ab1cecbe699ca88d63662dca4", 64u, expCatSha));
    CHECK(catSha == expCatSha);

    NpacValidatedView view{};
    NpacValidateOptions opts{};
    opts.verifyPayloadSize = true;
    opts.totalPayloadBytes = 24u;
    CHECK(ValidateNpacCatalog(npac200, sizeof(npac200), opts, view, err));
    CHECK(view.header.recordCount == 2u && view.expectedPayloadBytes == 24u);
    CHECK(view.RecordAt(0u).guid == r0.guid && view.RecordAt(1u).guid == r1.guid);

    // 3c. NPAC malformed vectors (asset-catalog.md §5)
    // Overlap: record 1 payloadOffset changed from 12 -> 11
    uint8_t badOverlap[200]{};
    memcpy(badOverlap, npac200, 200u);
    WriteLe64(badOverlap + 112u + 24u, 11u);
    CHECK(!ValidateNpacCatalog(badOverlap, 200u, opts, view, err));
    CHECK(err.code == ContractError::InvalidEncoding && err.recordIndex == 1u);

    // Duplicate GUID: record 1 guid changed to record 0 guid
    uint8_t badDup[200]{};
    memcpy(badDup, npac200, 200u);
    WriteLe64(badDup + 112u, r0.guid.value);
    CHECK(!ValidateNpacCatalog(badDup, 200u, opts, view, err));
    CHECK(err.code == ContractError::DuplicateKey && err.recordIndex == 1u);

    // Zero GUID
    uint8_t badZero[200]{};
    memcpy(badZero, npac200, 200u);
    WriteLe64(badZero + 32u, 0u);
    CHECK(!ValidateNpacCatalog(badZero, 200u, opts, view, err));
    CHECK(err.code == ContractError::InvalidArgument && err.recordIndex == 0u);

    // Unknown kind (kind = 9)
    uint8_t badKind[200]{};
    memcpy(badKind, npac200, 200u);
    WriteLe16(badKind + 32u + 12u, 9u);
    CHECK(!ValidateNpacCatalog(badKind, 200u, opts, view, err));
    CHECK(err.code == ContractError::IncompatibleContent);

    // 2-record mutual dependency cycle (0 -> 1, 1 -> 0)
    uint8_t badCycle[208]{};
    NpacHeader hCyc{};
    hCyc.recordCount = 2u;
    hCyc.edgeCount = 2u;
    hCyc.rootCount = 2u;
    EncodeNpacHeader(hCyc, badCycle);
    NpacRecord c0 = r0;
    c0.edgeStart = 0u;
    c0.edgeCount = 1u;
    NpacRecord c1 = r1;
    c1.edgeStart = 1u;
    c1.edgeCount = 1u;
    EncodeNpacRecord(c0, badCycle + 32u);
    EncodeNpacRecord(c1, badCycle + 112u);
    WriteLe32(badCycle + 192u, 1u); // 0 -> 1
    WriteLe32(badCycle + 196u, 0u); // 1 -> 0
    WriteLe32(badCycle + 200u, 0u);
    WriteLe32(badCycle + 204u, 1u);
    CHECK(!ValidateNpacCatalog(badCycle, sizeof(badCycle), opts, view, err));
    CHECK(err.code == ContractError::CyclicDependency);

    // 3d. 7-entry NPAC closure digest invariance & selective propagation (asset-catalog.md §5)
    NpacRecord recs7[7]{};
    const uint64_t guids7[7] = {
        UINT64_C(0xab00000000000001), UINT64_C(0xab00000000000101), UINT64_C(0xab00000000000102),
        UINT64_C(0xab00000000000201), UINT64_C(0xab00000000000202), UINT64_C(0xab00000000000203),
        UINT64_C(0xab00000000000204)};
    const CatalogKind kinds7[7] = {CatalogKind::EffectNef1, CatalogKind::Material,    CatalogKind::Material,
                                   CatalogKind::TextureNrg1, CatalogKind::TextureNrg1, CatalogKind::TextureNrg1,
                                   CatalogKind::TextureNrg1};
    uint64_t off7 = 0u;
    for (uint32_t i = 0u; i < 7u; ++i) {
        recs7[i].guid = AssetGUID{guids7[i]};
        recs7[i].kind = kinds7[i];
        recs7[i].bodyVersion = 1u;
        recs7[i].contentVersion = 1u;
        recs7[i].payloadOffset = off7;
        recs7[i].payloadBytes = 16u;
        recs7[i].edgeStart = (i == 0u) ? 0u : 6u;
        recs7[i].edgeCount = (i == 0u) ? 6u : 0u;
        recs7[i].sha256 = Sha256Compute(&guids7[i], 8u);
        off7 += 16u;
    }
    Sha256Digest closureA[7]{};
    for (uint32_t i = 1u; i < 7u; ++i) {
        closureA[i] = ComputeNpacClosureDigest(recs7[i], nullptr, 0u);
    }
    closureA[0] = ComputeNpacClosureDigest(recs7[0], closureA + 1u, 6u);

    // Mutate only 0202 (index 4): only index 4 and root index 0 closure digests change!
    recs7[4].sha256.bytes[0] ^= 0xFFu;
    recs7[4].contentVersion = 2u;
    Sha256Digest closureB[7]{};
    for (uint32_t i = 1u; i < 7u; ++i) {
        closureB[i] = ComputeNpacClosureDigest(recs7[i], nullptr, 0u);
    }
    closureB[0] = ComputeNpacClosureDigest(recs7[0], closureB + 1u, 6u);
    CHECK(closureB[0] != closureA[0]);
    CHECK(closureB[4] != closureA[4]);
    CHECK(closureB[1] == closureA[1] && closureB[2] == closureA[2] && closureB[3] == closureA[3] &&
          closureB[5] == closureA[5] && closureB[6] == closureA[6]);
}

// ============================================================================
// 4. Exact Spec Vector #2: NBL1 + PrefabTree NPTR v1 572B (components.md)
// ============================================================================

void TestPrefabTreeNptrVector() noexcept {
    printf("[P01] TestPrefabTreeNptrVector...\n");

    uint8_t wire[572]{};
    // 4-byte NBL1 envelope
    WriteLe32(wire + 0u, kMagicNbl1);
    uint8_t* body = wire + 4u;

    // Header (64B): intervals (64,2) (96,3) (288,2) (368,4) (464,2) (528,40), total body = 568B
    WriteLe32(body + 0u, kMagicNptr);
    WriteLe16(body + 4u, 1u);
    WriteLe16(body + 6u, 64u);
    WriteLe32(body + 8u, 568u);
    WriteLe32(body + 12u, 0u);
    WriteLe32(body + 16u, 64u);
    WriteLe32(body + 20u, 2u);
    WriteLe32(body + 24u, 96u);
    WriteLe32(body + 28u, 3u);
    WriteLe32(body + 32u, 288u);
    WriteLe32(body + 36u, 2u);
    WriteLe32(body + 40u, 368u);
    WriteLe32(body + 44u, 4u);
    WriteLe32(body + 48u, 464u);
    WriteLe32(body + 52u, 2u);
    WriteLe32(body + 56u, 528u);
    WriteLe32(body + 60u, 40u);

    // Sites (offset 64, count 2): site 2, site 3 (high=0, low=2/3)
    WriteLe64(body + 64u, 0u);
    WriteLe64(body + 72u, 2u);
    WriteLe64(body + 80u, 0u);
    WriteLe64(body + 88u, 3u);

    // Helper to encode 64B NPTR node
    const auto writeNode = [&](uint32_t idx, uint64_t idLow, uint32_t sStart, uint32_t sCnt, uint32_t parent,
                               uint32_t sibOrder) noexcept {
        uint8_t* p = body + 96u + idx * 64u;
        WriteLe64(p + 0u, 0u);
        WriteLe64(p + 8u, idLow);
        WriteLe32(p + 16u, sStart);
        WriteLe32(p + 20u, sCnt);
        WriteLe32(p + 24u, parent);
        WriteLe32(p + 28u, sibOrder);
        WriteLeF32(p + 32u, 1.0f);
        WriteLeF32(p + 36u, 0.0f);
        WriteLeF32(p + 40u, 0.0f);
        WriteLeF32(p + 44u, 0.0f);
        WriteLeF32(p + 48u, 1.0f);
        WriteLeF32(p + 52u, 0.0f);
        WriteLe32(p + 56u, 3u); // active | visible
        WriteLe32(p + 60u, 0u);
    };
    writeNode(0u, 1u, 0u, 0u, UINT32_MAX, 0u); // Root
    writeNode(1u, 9u, 0u, 1u, 0u, 0u);         // Left weapon (site 2)
    writeNode(2u, 9u, 1u, 1u, 0u, 1u);         // Right weapon (site 3)

    // Components (offset 288, count 2): on node 1 and node 2
    const auto writeComp = [&](uint32_t idx, uint32_t nodeIdx, uint32_t fieldStart) noexcept {
        uint8_t* p = body + 288u + idx * 40u;
        WriteLe32(p + 0u, nodeIdx);
        WriteLe32(p + 4u, 0u);
        WriteLe64(p + 8u, 7u);
        WriteLe64(p + 16u, 0x41u);
        WriteLe32(p + 24u, 1u);
        WriteLe32(p + 28u, 1u); // enabled
        WriteLe32(p + 32u, fieldStart);
        WriteLe32(p + 36u, 2u);
    };
    writeComp(0u, 1u, 0u);
    writeComp(1u, 2u, 2u);

    // Fields (offset 368, count 4): 101(RGBA 16B), 102(RefIndex 4B) x 2 => 40B value pool
    const auto writeField = [&](uint32_t idx, uint64_t fieldId, uint16_t type, uint32_t valOff,
                                uint32_t valLen) noexcept {
        uint8_t* p = body + 368u + idx * 24u;
        WriteLe64(p + 0u, fieldId);
        WriteLe16(p + 8u, type);
        WriteLe16(p + 10u, 0u);
        WriteLe32(p + 12u, valOff);
        WriteLe32(p + 16u, valLen);
        WriteLe32(p + 20u, 0u);
    };
    writeField(0u, 101u, static_cast<uint16_t>(PrefabFieldType::RgbaF32), 0u, 16u);
    writeField(1u, 102u, static_cast<uint16_t>(PrefabFieldType::RefIndex), 16u, 4u);
    writeField(2u, 101u, static_cast<uint16_t>(PrefabFieldType::RgbaF32), 20u, 16u);
    writeField(3u, 102u, static_cast<uint16_t>(PrefabFieldType::RefIndex), 36u, 4u);

    // Refs (offset 464, count 2): internal ref -> node 1, internal ref -> node 2
    const auto writeRef = [&](uint32_t idx, uint32_t targetNode) noexcept {
        uint8_t* p = body + 464u + idx * 32u;
        WriteLe32(p + 0u, 0u); // Internal
        WriteLe32(p + 4u, targetNode);
        WriteLe64(p + 8u, 0u);
        WriteLe64(p + 16u, 0u);
        WriteLe64(p + 24u, 0u);
    };
    writeRef(0u, 1u);
    writeRef(1u, 2u);

    // Value pool (offset 528, 40B):
    // Left RGBA = (1, 1, 1, 1), ref = 0; Right RGBA = (1, 0.25, 0.25, 1), ref = 1
    uint8_t* vp = body + 528u;
    WriteLeF32(vp + 0u, 1.0f);
    WriteLeF32(vp + 4u, 1.0f);
    WriteLeF32(vp + 8u, 1.0f);
    WriteLeF32(vp + 12u, 1.0f);
    WriteLe32(vp + 16u, 0u);
    WriteLeF32(vp + 20u, 1.0f);
    WriteLeF32(vp + 24u, 0.25f); // Body offset 528 + 24 = 552 -> 00 00 80 3e!
    WriteLeF32(vp + 28u, 0.25f);
    WriteLeF32(vp + 32u, 1.0f);
    WriteLe32(vp + 36u, 1u);

    CHECK(body[552u] == 0x00u && body[553u] == 0x00u && body[554u] == 0x80u && body[555u] == 0x3eu);

    const Sha256Digest nptrSha = Sha256Compute(wire, sizeof(wire));
    PrintDigest("NBL1+NPTR 572B SHA-256", nptrSha);
    Sha256Digest expNptrSha{};
    CHECK(ParseSha256Hex("665daa8d87bef4db50d46f0bda164ec0b1d8f1271d8ab0db0f975258fb5406f6", 64u, expNptrSha));
    CHECK(nptrSha == expNptrSha);

    const uint8_t* unwrapped = nullptr;
    size_t unwrappedLen = 0u;
    FirstError err{};
    CHECK(UnwrapNbl1Envelope(wire, sizeof(wire), unwrapped, unwrappedLen, err));
    CHECK(unwrappedLen == 568u);

    NptrHeader hdr{};
    CHECK(ValidateNptrBody(unwrapped, unwrappedLen, 1u, hdr, err));
    CHECK(hdr.nodes.count == 3u && hdr.components.count == 2u && hdr.fields.count == 4u);

    // Malformed NBL1 + 1-byte body (asset-catalog.md §5)
    const uint8_t badNbl1Body[5] = {'N', 'B', 'L', '1', 0x42u};
    CHECK(UnwrapNbl1Envelope(badNbl1Body, sizeof(badNbl1Body), unwrapped, unwrappedLen, err));
    CHECK(!ValidateNptrBody(unwrapped, unwrappedLen, 1u, hdr, err));

    // Malformed NPTR: forward parent index (node 1 parent = 2)
    uint8_t badParent[568]{};
    memcpy(badParent, body, 568u);
    WriteLe32(badParent + 96u + 64u + 24u, 2u);
    CHECK(!ValidateNptrBody(badParent, 568u, 1u, hdr, err));
    CHECK(err.code == ContractError::CyclicDependency);

    // Malformed NPTR: NaN in RGBA value
    uint8_t badNan[568]{};
    memcpy(badNan, body, 568u);
    WriteLe32(badNan + 552u, 0x7FC00000u);
    CHECK(!ValidateNptrBody(badNan, 568u, 1u, hdr, err));
    CHECK(err.code == ContractError::InvalidArgument);
}

// ============================================================================
// 5. Exact Spec Vector #3: NAT2 12400B & NSM1 (sprite.md §2.1, §2.2)
// ============================================================================

void TestNat2AndNsm1Vectors() noexcept {
    printf("[P01] TestNat2AndNsm1Vectors...\n");

    // NAT2: 2 pages (64x32, 32x32), 3 entries => total 12400 bytes (sprite.md §2.1)
    static uint8_t nat2[12400]{};
    memset(nat2, 0, sizeof(nat2));
    WriteLe32(nat2 + 0u, kMagicNat2);
    WriteLe32(nat2 + 4u, 3u); // premul | extruded
    WriteLe32(nat2 + 8u, 2u);
    WriteLe32(nat2 + 12u, 3u);
    WriteLe32(nat2 + 16u, 0u);
    // Page 0: 64x32 at offset 112, 8192B
    WriteLe16(nat2 + 20u, 64u);
    WriteLe16(nat2 + 22u, 32u);
    WriteLe32(nat2 + 24u, 112u);
    WriteLe32(nat2 + 28u, 8192u);
    // Page 1: 32x32 at offset 8304, 4096B
    WriteLe16(nat2 + 36u, 32u);
    WriteLe16(nat2 + 38u, 32u);
    WriteLe32(nat2 + 40u, 8304u);
    WriteLe32(nat2 + 44u, 4096u);
    // 3 entries starting at offset 52
    const auto writeTile = [&](uint32_t idx, uint64_t guid, uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                               uint16_t page) noexcept {
        uint8_t* p = nat2 + 52u + idx * 20u;
        WriteLe64(p + 0u, guid);
        WriteLe16(p + 8u, x);
        WriteLe16(p + 10u, y);
        WriteLe16(p + 12u, w);
        WriteLe16(p + 14u, h);
        WriteLe16(p + 16u, page);
        WriteLe16(p + 18u, 0u);
    };
    writeTile(0u, UINT64_C(0x1001), 1u, 1u, 10u, 10u, 0u);
    writeTile(1u, UINT64_C(0x1002), 14u, 1u, 10u, 10u, 0u);
    writeTile(2u, UINT64_C(0x1003), 1u, 1u, 10u, 10u, 1u);

    Nat2Header natHdr{};
    FirstError err{};
    CHECK(ValidateNat2Payload(nat2, sizeof(nat2), natHdr, err));
    CHECK(natHdr.pageCount == 2u && natHdr.entryCount == 3u);

    // All 3 spec negative vectors from sprite.md §2.1:
    // (1) Page 1 offset changed to 8303
    WriteLe32(nat2 + 40u, 8303u);
    CHECK(!ValidateNat2Payload(nat2, sizeof(nat2), natHdr, err));
    WriteLe32(nat2 + 40u, 8304u);
    // (2) Last entry pageIndex changed to 2 (out of range)
    WriteLe16(nat2 + 52u + 40u + 16u, 2u);
    CHECK(!ValidateNat2Payload(nat2, sizeof(nat2), natHdr, err));
    WriteLe16(nat2 + 52u + 40u + 16u, 1u);
    // (3) Truncated last byte (12399)
    CHECK(!ValidateNat2Payload(nat2, sizeof(nat2) - 1u, natHdr, err));

    // NSM1 valid 1-row body (64 + 80 = 144B)
    uint8_t nsm1[144]{};
    const Sha256Digest nat2Sha = Sha256Compute(nat2, sizeof(nat2));
    WriteLe32(nsm1 + 0u, kMagicNsm1);
    WriteLe16(nsm1 + 4u, 1u);
    WriteLe16(nsm1 + 6u, 80u);
    WriteLe32(nsm1 + 8u, 0u);
    WriteLe32(nsm1 + 12u, 1u);
    WriteLe64(nsm1 + 16u, UINT64_C(0x2000));
    memcpy(nsm1 + 24u, nat2Sha.bytes, kSha256Bytes);
    WriteLe32(nsm1 + 56u, 0u);
    WriteLe32(nsm1 + 60u, 0u);
    // Row 0
    uint8_t* row = nsm1 + 64u;
    WriteLe64(row + 0u, UINT64_C(0x1001));
    WriteLe64(row + 8u, UINT64_C(0x3001));
    WriteLe16(row + 16u, 0u);
    WriteLe16(row + 18u, 0u);
    WriteLe16(row + 20u, 100u);
    WriteLe16(row + 22u, 60u);
    WriteLe16(row + 24u, 10u);
    WriteLe16(row + 26u, 8u);
    WriteLe16(row + 28u, 40u);
    WriteLe16(row + 30u, 20u);
    WriteLeF32(row + 32u, 1.0f);
    WriteLeF32(row + 36u, 0.25f);
    WriteLeF32(row + 40u, 0.5f);
    WriteLe32(row + 52u, kNsm1FlagRotated90Cw);
    WriteLe32(row + 56u, 1u);
    WriteLe32(row + 60u, 2u);

    Nsm1Header nsmHdr{};
    CHECK(ValidateNsm1Body(nsm1, sizeof(nsm1), 1u, nsmHdr, err));
    CHECK(nsmHdr.rowCount == 1u && nsmHdr.atlasGuid.value == UINT64_C(0x2000));

    // Malformed NSM1: non-empty row with zero atlasGuid
    WriteLe64(nsm1 + 16u, 0u);
    CHECK(!ValidateNsm1Body(nsm1, sizeof(nsm1), 1u, nsmHdr, err));
    CHECK(err.code == ContractError::MissingDependency);
    WriteLe64(nsm1 + 16u, UINT64_C(0x2000));

    // Regression (#69.2): 64-bit contour byte overflow that would truncate on 32-bit size_t (wasm32):
    // vCount = 0x20000001u, iCount = 3u -> totalContour = 0x100000014ULL (truncates to 20u in 32-bit size_t)
    uint8_t nsmContour[144 + 24]{};
    memcpy(nsmContour, nsm1, 144u);
    WriteLe32(nsmContour + 56u, 24u); // contourBytes = 24
    WriteLe32(nsmContour + 64u + 64u, 0u); // cOff = 0
    WriteLe32(nsmContour + 64u + 68u, 0x20000001u); // vCount
    WriteLe32(nsmContour + 64u + 72u, 3u); // iCount
    CHECK(!ValidateNsm1Body(nsmContour, sizeof(nsmContour), 1u, nsmHdr, err));
    CHECK(err.code == ContractError::InvalidEncoding);
}

// ============================================================================
// 6. Exact Spec Vector #4: NBL1 + NEF1 v1 1092B 4-Node Effect (effect-cook.md)
// ============================================================================

void TestNef1MicroVector() noexcept {
    printf("[P01] TestNef1MicroVector...\n");

    uint8_t wire[1092]{};
    WriteLe32(wire + 0u, kMagicNbl1);
    uint8_t* b = wire + 4u;

    // Header (144B)
    WriteLe32(b + 0u, kMagicNef1);
    WriteLe16(b + 4u, 1u);
    WriteLe16(b + 6u, 144u);
    WriteLe32(b + 8u, 1088u);
    WriteLe16(b + 12u, 2u); // sourceSchema
    b[14u] = 0u;            // High
    b[15u] = 0u;            // Visual
    WriteLe64(b + 16u, UINT64_C(0xab00000000000001));
    WriteLe64(b + 24u, 424242u);
    WriteLe32(b + 32u, 0u);
    WriteLe16(b + 36u, 120u);
    b[38u] = 1u; // Auto
    b[39u] = 1u; // Continuous
    WriteLe32(b + 40u, 15u); // featureBits
    WriteLe32(b + 44u, 5u);  // maxAliveSlots
    WriteLe32(b + 48u, 32u); // maxHistoryPoints
    WriteLe32(b + 52u, 1u);  // maxParentEventsPerStep
    WriteLe32(b + 56u, 2u);  // maxCascadeBirthsPerStep
    WriteLe32(b + 60u, 0u);
    // 9 section pairs (offset, count)
    WriteLe32(b + 64u, 144u); WriteLe32(b + 68u, 3u);  // G
    WriteLe32(b + 72u, 216u); WriteLe32(b + 76u, 4u);  // N
    WriteLe32(b + 80u, 536u); WriteLe32(b + 84u, 4u);  // B
    WriteLe32(b + 88u, 600u); WriteLe32(b + 92u, 1u);  // E
    WriteLe32(b + 96u, 616u); WriteLe32(b + 100u, 3u); // K
    WriteLe32(b + 104u, 640u); WriteLe32(b + 108u, 4u); // O
    WriteLe32(b + 112u, 768u); WriteLe32(b + 116u, 1u); // H
    WriteLe32(b + 120u, 792u); WriteLe32(b + 124u, 6u); // D
    WriteLe32(b + 128u, 888u); WriteLe32(b + 132u, 5u); // V

    // G (offset 144, 3 rows x 24B)
    const auto writeG = [&](uint32_t idx, uint32_t minId, uint16_t mask, uint8_t sem, uint8_t pkg, uint32_t alive,
                            uint32_t hist, uint32_t pe, uint32_t cb) noexcept {
        uint8_t* p = b + 144u + idx * 24u;
        WriteLe32(p + 0u, minId);
        WriteLe16(p + 4u, mask);
        p[6u] = sem;
        p[7u] = pkg;
        WriteLe32(p + 8u, alive);
        WriteLe32(p + 12u, hist);
        WriteLe32(p + 16u, pe);
        WriteLe32(p + 20u, cb);
    };
    writeG(0u, 10u, 1u, 7u, 3u, 1u, 0u, 0u, 0u);
    writeG(1u, 20u, 6u, 5u, 1u, 3u, 0u, 1u, 2u);
    writeG(2u, 40u, 8u, 5u, 1u, 1u, 32u, 0u, 0u);

    // N (offset 216, 4 rows x 80B)
    const auto writeN = [&](uint32_t idx, uint32_t id, uint16_t gRow, uint8_t space, uint8_t feat, uint32_t maxP,
                            uint32_t needs, uint64_t lifeNs, float sx, float sy, float vx, float vy, float angV,
                            float spdLim, uint32_t bS, uint32_t bC, uint32_t eS, uint32_t eC, uint32_t kS,
                            uint32_t kC, uint32_t oS, uint32_t oC) noexcept {
        uint8_t* p = b + 216u + idx * 80u;
        WriteLe32(p + 0u, id);
        WriteLe16(p + 4u, gRow);
        p[6u] = space;
        p[7u] = feat;
        WriteLe32(p + 8u, maxP);
        WriteLe32(p + 12u, needs);
        WriteLe64(p + 16u, lifeNs);
        WriteLeF32(p + 24u, sx);
        WriteLeF32(p + 28u, sy);
        WriteLeF32(p + 32u, vx);
        WriteLeF32(p + 36u, vy);
        WriteLeF32(p + 40u, angV);
        WriteLeF32(p + 44u, spdLim);
        WriteLe32(p + 48u, bS);
        WriteLe32(p + 52u, bC);
        WriteLe32(p + 56u, eS);
        WriteLe32(p + 60u, eC);
        WriteLe32(p + 64u, kS);
        WriteLe32(p + 68u, kC);
        WriteLe32(p + 72u, oS);
        WriteLe32(p + 76u, oC);
    };
    writeN(0u, 10u, 0u, 1u, 1u, 1u, 3u, 750000000u, 48.f, 48.f, 0.f, 0.f, 2.f, 0.f, 0u, 1u, 0u, 0u, 0u, 3u, 0u, 1u);
    writeN(1u, 20u, 1u, 0u, 2u, 1u, 7u, 250000000u, 16.f, 16.f, 0.f, -12.f, 0.f, 12.f, 1u, 2u, 0u, 0u, 3u, 0u, 1u, 1u);
    writeN(2u, 30u, 1u, 0u, 4u, 2u, 3u, 250000000u, 3.f, 3.f, 6.f, 0.f, 0.f, 0.f, 3u, 0u, 0u, 1u, 3u, 0u, 2u, 1u);
    writeN(3u, 40u, 2u, 0u, 8u, 1u, 11u, 500000000u, 8.f, 8.f, 120.f, 0.f, 0.f, 0.f, 3u, 1u, 1u, 0u, 3u, 0u, 3u, 1u);

    // B (offset 536, 4 rows x 16B)
    const auto writeB = [&](uint32_t idx, uint64_t tNs, uint32_t cnt, uint32_t decl) noexcept {
        uint8_t* p = b + 536u + idx * 16u;
        WriteLe64(p + 0u, tNs);
        WriteLe32(p + 8u, cnt);
        WriteLe32(p + 12u, decl);
    };
    writeB(0u, 0u, 1u, 0u);
    writeB(1u, 12500000u, 1u, 0u);
    writeB(2u, 262500000u, 2u, 1u);
    writeB(3u, 0u, 1u, 0u);

    // E (offset 600, 1 row x 16B): row 1 -> 2, count 2, inherit 0.5
    WriteLe16(b + 600u, 1u);
    WriteLe16(b + 602u, 2u);
    WriteLe32(b + 604u, 2u);
    WriteLeF32(b + 608u, 0.5f);
    WriteLe32(b + 612u, 0u);

    // K (offset 616, 3 rows x 8B)
    WriteLeF32(b + 616u, 0.0f); WriteLeF32(b + 620u, 0.0f);
    WriteLeF32(b + 624u, 0.5f); WriteLeF32(b + 628u, 1.0f);
    WriteLeF32(b + 632u, 1.0f); WriteLeF32(b + 636u, 0.0f);

    // O (offset 640, 4 rows x 32B)
    const auto writeO = [&](uint32_t idx, uint16_t nRow, uint8_t kind, int32_t order, uint16_t matD, uint16_t texD,
                            int32_t hRow, uint32_t vS, uint32_t vC, uint32_t pathMask) noexcept {
        uint8_t* p = b + 640u + idx * 32u;
        WriteLe16(p + 0u, nRow);
        p[2u] = kind;
        p[3u] = 0u;
        WriteLeI32(p + 4u, order);
        WriteLe16(p + 8u, matD);
        WriteLe16(p + 10u, texD);
        WriteLeI32(p + 12u, hRow);
        WriteLe32(p + 16u, vS);
        WriteLe32(p + 20u, vC);
        WriteLe16(p + 24u, 0u);
        WriteLe16(p + 26u, 0u);
        WriteLe32(p + 28u, pathMask);
    };
    writeO(0u, 0u, 0u, -2, 0u, 2u, -1, 0u, 2u, 3u);
    writeO(1u, 1u, 0u, -1, 1u, 3u, -1, 2u, 1u, 1u);
    writeO(2u, 2u, 0u, 2, 0u, 4u, -1, 3u, 1u, 1u);
    writeO(3u, 3u, 1u, 1, 1u, 5u, 0, 4u, 1u, 1u);

    // H (offset 768, 1 row x 24B): cap=32, flags=1(keepTail), life=125ms, spacing=1, width=2
    WriteLe32(b + 768u, 32u);
    WriteLe32(b + 772u, 1u);
    WriteLe64(b + 776u, 125000000u);
    WriteLeF32(b + 784u, 1.0f);
    WriteLeF32(b + 788u, 2.0f);

    // D (offset 792, 6 rows x 16B)
    const uint64_t depGuids[6] = {
        UINT64_C(0xab00000000000101), UINT64_C(0xab00000000000102), UINT64_C(0xab00000000000201),
        UINT64_C(0xab00000000000202), UINT64_C(0xab00000000000203), UINT64_C(0xab00000000000204)};
    const uint16_t depKinds[6] = {5u, 5u, 1u, 1u, 1u, 1u};
    for (uint32_t d = 0u; d < 6u; ++d) {
        uint8_t* p = b + 792u + d * 16u;
        WriteLe64(p + 0u, depGuids[d]);
        WriteLe32(p + 8u, 0u);
        WriteLe16(p + 12u, depKinds[d]);
        WriteLe16(p + 14u, 0u);
    }

    // V (offset 888, 5 rows x 40B)
    const auto writeV = [&](uint32_t idx, uint16_t outRow, uint8_t pathBit, uint32_t layoutId,
                            const char* tag) noexcept {
        uint8_t* p = b + 888u + idx * 40u;
        WriteLe16(p + 0u, outRow);
        p[2u] = pathBit;
        p[3u] = 0u;
        WriteLe32(p + 4u, layoutId);
        const Sha256Digest vd = Sha256Compute(tag, strlen(tag));
        memcpy(p + 8u, vd.bytes, kSha256Bytes);
    };
    writeV(0u, 0u, 1u, 1u, "fx/0/1");
    writeV(1u, 0u, 2u, 2u, "fx/0/2");
    writeV(2u, 1u, 1u, 1u, "fx/1/1");
    writeV(3u, 2u, 1u, 1u, "fx/2/1");
    writeV(4u, 3u, 1u, 3u, "fx/3/1");

    const Sha256Digest nefSha = Sha256Compute(wire, sizeof(wire));
    PrintDigest("NBL1+NEF1 1092B SHA-256", nefSha);
    Sha256Digest expNefSha{};
    CHECK(ParseSha256Hex("af7eac9417e902e748ad3b3b8d5224ee0b3254bd9f140ec7f0cc11e1aae9cadb", 64u, expNefSha));
    CHECK(nefSha == expNefSha);

    const uint8_t* unwrapped = nullptr;
    size_t unwrappedLen = 0u;
    FirstError err{};
    CHECK(UnwrapNbl1Envelope(wire, sizeof(wire), unwrapped, unwrappedLen, err));
    CHECK(unwrappedLen == 1088u);

    Nef1Header hdr{};
    CHECK(ValidateNef1Body(unwrapped, unwrappedLen, 1u, hdr, err));
    CHECK(hdr.groups.count == 3u && hdr.nodes.count == 4u && hdr.variants.count == 5u);

    // Exact 3 inner corruption vectors from effect-cook.md §5:
    // (1) Body offset 132: V row count 5 -> 6 (remaining-bytes check)
    uint8_t bad1[1088]{};
    memcpy(bad1, b, 1088u);
    WriteLe32(bad1 + 132u, 6u);
    CHECK(!ValidateNef1Body(bad1, 1088u, 1u, hdr, err));
    CHECK(err.code == ContractError::InvalidEncoding && err.stage == ErrorStage::PayloadDecode);

    // (2) Body offset 752: last output V start 4 -> 5 (structural segment check)
    uint8_t bad2[1088]{};
    memcpy(bad2, b, 1088u);
    WriteLe32(bad2 + 752u, 5u);
    CHECK(!ValidateNef1Body(bad2, 1088u, 1u, hdr, err));
    CHECK(err.code == ContractError::InvalidEncoding && err.stage == ErrorStage::PayloadDecode);

    // (3) Body offset 174: group 1 semantic candidates 5 -> 7 (semantic death/speedLimit exclusion)
    uint8_t bad3[1088]{};
    memcpy(bad3, b, 1088u);
    bad3[174u] = 7u;
    CHECK(!ValidateNef1Body(bad3, 1088u, 1u, hdr, err));
    CHECK(err.code == ContractError::IncompatibleContent && err.stage == ErrorStage::SemanticValidate);

    // (4) Regression (#69.3): uint32_t sumAlive overflow (node 0 maxP = 0xFFFFFFFF, node 1 maxP = 2 wraps to 1)
    uint8_t bad4[1088]{};
    memcpy(bad4, b, 1088u);
    WriteLe32(bad4 + 216u + 0u * 80u + 8u, 0xFFFFFFFFu);
    WriteLe32(bad4 + 216u + 1u * 80u + 8u, 2u);
    CHECK(!ValidateNef1Body(bad4, 1088u, 1u, hdr, err));
    CHECK(err.code == ContractError::SizeOverflow && err.stage == ErrorStage::SemanticValidate);
}

// ============================================================================
// 7. Unified Command Table, Exact Quotas (1024/256/64/2048) & Wire Vectors
// ============================================================================

void TestCommandTableAndQuotas() noexcept {
    printf("[P01] TestCommandTableAndQuotas...\n");

    const WorldKey wA = WorldKey::Pack(1u, 1u);
    const WorldKey wB = WorldKey::Pack(2u, 1u);
    const ExecutionContextIdentity ctx{1u, wA, 3u, 0u, 1u, 1u, 1u};

    CommandBatchHeader initHdr{};
    initHdr.domain = RequestDomain::FixedStep;
    initHdr.programVersion = ctx.programVersion;
    initHdr.session = ctx.session;
    initHdr.world = ctx.world;
    initHdr.stepOrRoundSeq = 42u;
    initHdr.batchSeq = 1u;

    static uint8_t buf[kMaxBatchPayloadBytes]{};

    // 7a. Positive round-trip with intra-batch local ref & high-bit-set AssetGUID
    {
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        LocalTempRef heroRef{};
        uint8_t prefabParam[8]{};
        WriteLe64(prefabParam, UINT64_C(0xab00000000000002));
        CHECK(writer.AppendCommand(CommandOpCode::PrefabInstantiate, TargetTag::Global, UINT32_MAX, 1u, prefabParam,
                                   8u, &heroRef));
        CHECK(heroRef.IsValid() && heroRef.batchOrdinal == 0u);

        CHECK(writer.AppendCommand(CommandOpCode::ComponentSetEnabled, TargetTag::BatchLocalRef, heroRef.batchOrdinal,
                                   2u, nullptr, 0u));

        uint8_t vfxParam[8]{};
        WriteLe64(vfxParam, UINT64_C(0xab00000000000001));
        LocalTempRef fxRef{};
        CHECK(writer.AppendCommand(CommandOpCode::VfxPlay, TargetTag::BatchLocalRef, heroRef.batchOrdinal, 3u,
                                   vfxParam, 8u, &fxRef));
        CHECK(fxRef.IsValid() && fxRef.batchOrdinal == 2u);
        CHECK(!writer.HasError() && writer.RecordCount() == 3u);

        CommandBatchHeader outHdr{};
        BatchQuotaCounters outCounters{};
        FirstError err{};
        CHECK(ValidateCommandBatchWire(buf, writer.BytesWritten(), ctx, outHdr, outCounters, err));
        CHECK(outCounters.totalOps == 3u && outCounters.sceneOps == 2u && outCounters.vfxOps == 1u);

        // Cross-world rejection
        ExecutionContextIdentity wrongWorld = ctx;
        wrongWorld.world = wB;
        CHECK(!ValidateCommandBatchWire(buf, writer.BytesWritten(), wrongWorld, outHdr, outCounters, err));
        CHECK(err.code == ContractError::CrossContext);

        // Protocol digest mismatch rejection
        uint8_t badDigest[512]{};
        memcpy(badDigest, buf, writer.BytesWritten());
        badDigest[8u] ^= 0x01u;
        CHECK(!ValidateCommandBatchWire(badDigest, writer.BytesWritten(), ctx, outHdr, outCounters, err));
        CHECK(err.code == ContractError::VersionMismatch);
    }

    // 7b. Exact Scene quota: 1024 passes, 1025 fails with OutOfCapacity
    {
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        for (uint32_t i = 0u; i < kMaxSceneOpsPerStep; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::SceneSetLocalTransform, TargetTag::Global, UINT32_MAX, i + 1u,
                                       nullptr, 0u));
        }
        CHECK(!writer.HasError() && writer.Counters().sceneOps == 1024u);
        CHECK(!writer.AppendCommand(CommandOpCode::SceneSetLocalTransform, TargetTag::Global, UINT32_MAX, 1025u,
                                    nullptr, 0u));
        CHECK(writer.HasError());
        CHECK(writer.First().code == ContractError::OutOfCapacity);
        CHECK(writer.First().opIndex == 1025u);
        CHECK(writer.First().requiredCapacity == 1025u && writer.First().availableCapacity == 1024u);
        CHECK(writer.RecordCount() == 1024u);
    }

    // 7c. Exact UI quota: 256 passes, 257 fails with OutOfCapacity
    {
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        for (uint32_t i = 0u; i < kMaxUiOpsPerStep; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::UiBindInt32, TargetTag::Global, UINT32_MAX, i + 1u, nullptr, 0u));
        }
        CHECK(!writer.HasError() && writer.Counters().uiOps == 256u);
        CHECK(!writer.AppendCommand(CommandOpCode::UiBindInt32, TargetTag::Global, UINT32_MAX, 257u, nullptr, 0u));
        CHECK(writer.First().code == ContractError::OutOfCapacity && writer.First().opIndex == 257u);
        CHECK(writer.First().requiredCapacity == 257u && writer.First().availableCapacity == 256u);
    }

    // 7d. Exact VFX quota: 64 passes, 65 fails with OutOfCapacity
    {
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        uint8_t guidParam[8]{};
        WriteLe64(guidParam, UINT64_C(0xab00000000000001));
        for (uint32_t i = 0u; i < kMaxVfxOpsPerStep; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::VfxPlay, TargetTag::Global, UINT32_MAX, i + 1u, guidParam, 8u));
        }
        CHECK(!writer.HasError() && writer.Counters().vfxOps == 64u);
        CHECK(!writer.AppendCommand(CommandOpCode::VfxPlay, TargetTag::Global, UINT32_MAX, 65u, guidParam, 8u));
        CHECK(writer.First().code == ContractError::OutOfCapacity && writer.First().opIndex == 65u);
        CHECK(writer.First().requiredCapacity == 65u && writer.First().availableCapacity == 64u);
    }

    // 7e. Exact Mixed Total quota: 1024 Scene + 256 UI + 64 VFX + 704 ScriptField = 2048 passes;
    //     2049th (CameraSetRequest, None bucket) fails with OutOfCapacity(2049 / 2048)!
    {
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        uint64_t req = 1u;
        uint8_t guidParam[8]{};
        WriteLe64(guidParam, UINT64_C(0xab00000000000001));
        for (uint32_t i = 0u; i < kMaxSceneOpsPerStep; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::SceneSetEntityProps, TargetTag::Global, UINT32_MAX, req++,
                                       nullptr, 0u));
        }
        for (uint32_t i = 0u; i < kMaxUiOpsPerStep; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::UiBindBool, TargetTag::Global, UINT32_MAX, req++, nullptr, 0u));
        }
        for (uint32_t i = 0u; i < kMaxVfxOpsPerStep; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::VfxPlay, TargetTag::Global, UINT32_MAX, req++, guidParam, 8u));
        }
        for (uint32_t i = 0u; i < 704u; ++i) {
            CHECK(writer.AppendCommand(CommandOpCode::ScriptWriteFieldI64, TargetTag::Global, UINT32_MAX, req++,
                                       nullptr, 0u));
        }
        CHECK(!writer.HasError() && writer.RecordCount() == 2048u);

        // Validate full 2048-command wire buffer cleanly
        CommandBatchHeader outHdr{};
        BatchQuotaCounters outCounters{};
        FirstError err{};
        CHECK(ValidateCommandBatchWire(buf, writer.BytesWritten(), ctx, outHdr, outCounters, err));
        CHECK(outCounters.totalOps == 2048u && outCounters.sceneOps == 1024u && outCounters.uiOps == 256u &&
              outCounters.vfxOps == 64u);

        // 2049th command (Camera, still has sub-quota) hits total limit 2048!
        CHECK(!writer.AppendCommand(CommandOpCode::CameraSetRequest, TargetTag::Global, UINT32_MAX, req++, nullptr,
                                    0u));
        CHECK(writer.First().code == ContractError::OutOfCapacity && writer.First().opIndex == 2049u);
        CHECK(writer.First().requiredCapacity == 2049u && writer.First().availableCapacity == 2048u);
        CHECK(writer.RecordCount() == 2048u);
    }

    // 7f. Malformed command vectors: zero GUID, forward ref, non-creator ref, first-error immutability, strided slice
    {
        // Regression (#69.1): BufferTooSmall must NOT mutate Counters(), and invalid TargetTag rejected at writer!
        uint8_t tinyBuf[100]{}; // 80B header + 20B remaining (< 40B record)
        CommandBatchWriter tinyWriter(tinyBuf, sizeof(tinyBuf), initHdr);
        CHECK(!tinyWriter.AppendCommand(CommandOpCode::SceneSpawnEntity, TargetTag::Global, UINT32_MAX, 1u, nullptr,
                                        0u));
        CHECK(tinyWriter.HasError() && tinyWriter.First().code == ContractError::BufferTooSmall);
        CHECK(tinyWriter.RecordCount() == 0u && tinyWriter.BytesWritten() == kCommandBatchHeaderBytes);
        CHECK(tinyWriter.Counters().totalOps == 0u && tinyWriter.Counters().sceneOps == 0u &&
              tinyWriter.Counters().payloadBytes == kCommandBatchHeaderBytes);

        // Invalid TargetTag rejected cleanly without mutating counters
        CommandBatchWriter tagWriter(buf, sizeof(buf), initHdr);
        CHECK(!tagWriter.AppendCommand(CommandOpCode::SceneSpawnEntity, static_cast<TargetTag>(99u), UINT32_MAX, 1u,
                                       nullptr, 0u));
        CHECK(tagWriter.HasError() && tagWriter.First().code == ContractError::InvalidEncoding);
        CHECK(tagWriter.Counters().totalOps == 0u && tagWriter.Counters().sceneOps == 0u);
    }

    {
        // Zero GUID in VfxPlay
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        uint8_t zeroGuid[8]{};
        CHECK(!writer.AppendCommand(CommandOpCode::VfxPlay, TargetTag::Global, UINT32_MAX, 1u, zeroGuid, 8u));
        CHECK(writer.First().code == ContractError::InvalidArgument && writer.First().opIndex == 1u);

        // Subsequent 65 VFX appends must NOT overwrite first error
        uint8_t goodGuid[8]{};
        WriteLe64(goodGuid, UINT64_C(0xab00000000000001));
        for (uint32_t i = 0u; i < 65u; ++i) {
            CHECK(!writer.AppendCommand(CommandOpCode::VfxPlay, TargetTag::Global, UINT32_MAX, i + 2u, goodGuid, 8u));
        }
        CHECK(writer.First().code == ContractError::InvalidArgument && writer.First().opIndex == 1u);
    }

    {
        // Forward batch-local ref rejected both at writer and wire decoder!
        CommandBatchWriter writer(buf, sizeof(buf), initHdr);
        CHECK(!writer.AppendCommand(CommandOpCode::ComponentSetEnabled, TargetTag::BatchLocalRef, 1u, 1u, nullptr, 0u));
        CHECK(writer.First().code == ContractError::InvalidHandle && writer.First().opIndex == 1u);

        // Manually craft wire with forward local ref (op 0 referencing ordinal 1)
        CommandBatchWriter w2(buf, sizeof(buf), initHdr);
        CHECK(w2.AppendCommand(CommandOpCode::ComponentSetEnabled, TargetTag::Global, UINT32_MAX, 1u, nullptr, 0u));
        CHECK(w2.AppendCommand(CommandOpCode::SceneSpawnEntity, TargetTag::Global, UINT32_MAX, 2u, nullptr, 0u));
        // Mutate op 0 to BatchLocalRef -> 1
        buf[kCommandBatchHeaderBytes + 8u] = static_cast<uint8_t>(TargetTag::BatchLocalRef);
        WriteLe32(buf + kCommandBatchHeaderBytes + 24u, 1u);
        CommandBatchHeader outHdr{};
        BatchQuotaCounters outCounters{};
        FirstError err{};
        CHECK(!ValidateCommandBatchWire(buf, w2.BytesWritten(), ctx, outHdr, outCounters, err));
        CHECK(err.code == ContractError::InvalidHandle && err.opIndex == 1u);
    }

    {
        // Strided ParamSlice validation: valid Vec2 array + malformed overflow + NaN
        uint8_t pts[24]{};
        WriteLeF32(pts + 0u, 1.0f);  WriteLeF32(pts + 4u, 2.0f);
        WriteLeF32(pts + 8u, 3.0f);  WriteLeF32(pts + 12u, 4.0f);
        WriteLeF32(pts + 16u, 5.0f); WriteLeF32(pts + 20u, 6.0f);
        ParamSliceHeader slice{ParamScalarType::Vec2F32, 0u, 8u, 3u, 8u, 0u, 24u};
        FirstError err{};
        CHECK(ValidateParamSlice(slice, pts, sizeof(pts), err));

        // Stride overflow / wraparound check
        ParamSliceHeader badStride = slice;
        badStride.elementCount = 0x20000001u;
        CHECK(!ValidateParamSlice(badStride, pts, sizeof(pts), err));
        CHECK(err.code == ContractError::SizeOverflow);

        // NaN inside Vec2 point array
        WriteLe32(pts + 12u, 0x7FC00000u);
        CHECK(!ValidateParamSlice(slice, pts, sizeof(pts), err));
        CHECK(err.code == ContractError::InvalidArgument && err.recordIndex == 1u);

        // Round 7 ValidateParamSlice invariants:
        // (a) elementCount==0 with nullptr and non-zero offset within paramSize must return true without UB
        ParamSliceHeader emptySlice{ParamScalarType::Float32, 0u, 4u, 0u, 4u, 16u, 0u};
        CHECK(ValidateParamSlice(emptySlice, nullptr, 32u, err));
        // (b) elementCount > 0 with nullptr fails InvalidArgument
        ParamSliceHeader nullDataSlice{ParamScalarType::Float32, 0u, 4u, 1u, 4u, 0u, 4u};
        CHECK(!ValidateParamSlice(nullDataSlice, nullptr, 4u, err) && err.code == ContractError::InvalidArgument);
        // (c) non-zero flags, wrong elementWidth, stride < width, byteLength mismatch -> InvalidEncoding
        ParamSliceHeader badFlags = slice; badFlags.flags = 1u;
        CHECK(!ValidateParamSlice(badFlags, pts, sizeof(pts), err) && err.code == ContractError::InvalidEncoding);
        ParamSliceHeader badWidth = slice; badWidth.elementWidth = 4u;
        CHECK(!ValidateParamSlice(badWidth, pts, sizeof(pts), err) && err.code == ContractError::InvalidEncoding);
        ParamSliceHeader shortStride = slice; shortStride.strideBytes = 4u;
        CHECK(!ValidateParamSlice(shortStride, pts, sizeof(pts), err) && err.code == ContractError::InvalidEncoding);
        ParamSliceHeader paddedLen{ParamScalarType::Uint32, 0u, 4u, 2u, 4u, 0u, 12u};
        CHECK(!ValidateParamSlice(paddedLen, pts, sizeof(pts), err) && err.code == ContractError::InvalidEncoding);

        // (d) BoolU8 / Float64 / AssetGuid / EntityUuid / RgbaF32 / Affine2DF32 / Utf8Bytes validation
        uint8_t bools[2] = {0u, 1u};
        CHECK(ValidateParamSlice(ParamSliceHeader{ParamScalarType::BoolU8, 0u, 1u, 2u, 1u, 0u, 2u}, bools, 2u, err));
        bools[1] = 2u;
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::BoolU8, 0u, 1u, 2u, 1u, 0u, 2u}, bools, 2u, err) &&
              err.code == ContractError::InvalidArgument && err.recordIndex == 1u);

        uint8_t f64Buf[8]{};
        WriteLe64(f64Buf, UINT64_C(0x7FF0000000000000)); // +Inf
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::Float64, 0u, 8u, 1u, 8u, 0u, 8u}, f64Buf, 8u, err) &&
              err.code == ContractError::InvalidArgument);

        uint8_t zeroGuidBuf[8]{};
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::AssetGuid, 0u, 8u, 1u, 8u, 0u, 8u}, zeroGuidBuf, 8u,
                                  err) &&
              err.code == ContractError::InvalidArgument);

        uint8_t zeroUuidBuf[16]{};
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::EntityUuid, 0u, 16u, 1u, 16u, 0u, 16u}, zeroUuidBuf,
                                  16u, err) &&
              err.code == ContractError::InvalidArgument);

        uint8_t rgbaBuf[16]{};
        WriteLeF32(rgbaBuf + 0u, 1.0f); WriteLeF32(rgbaBuf + 4u, 0.5f);
        WriteLeF32(rgbaBuf + 8u, 0.25f); WriteLe32(rgbaBuf + 12u, 0xFF800000u); // -Inf alpha
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::RgbaF32, 0u, 16u, 1u, 16u, 0u, 16u}, rgbaBuf, 16u,
                                  err) &&
              err.code == ContractError::InvalidArgument);

        uint8_t affineBuf[24]{};
        WriteLeF32(affineBuf + 0u, 1.0f); WriteLeF32(affineBuf + 16u, 1.0f);
        CHECK(ValidateParamSlice(ParamSliceHeader{ParamScalarType::Affine2DF32, 0u, 24u, 1u, 24u, 0u, 24u}, affineBuf,
                                 24u, err));
        WriteLe32(affineBuf + 20u, 0x7FC00000u); // NaN ty
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::Affine2DF32, 0u, 24u, 1u, 24u, 0u, 24u}, affineBuf,
                                  24u, err) &&
              err.code == ContractError::InvalidArgument);

        const uint8_t okUtf8[4] = {'o', 'k', 0xC3u, 0xA9u};
        const uint8_t badUtf8[3] = {0xEDu, 0xA0u, 0x80u}; // surrogate
        CHECK(ValidateParamSlice(ParamSliceHeader{ParamScalarType::Utf8Bytes, 0u, 1u, 4u, 1u, 0u, 4u}, okUtf8, 4u, err));
        CHECK(!ValidateParamSlice(ParamSliceHeader{ParamScalarType::Utf8Bytes, 0u, 1u, 3u, 1u, 0u, 3u}, badUtf8, 3u,
                                  err) &&
              err.code == ContractError::InvalidEncoding);
    }

    // 7g. Round 7 CommandBatchWriter & ValidateCommandBatchWire invariants:
    //     invalid expectedCtx, non-zero rec.flags, non-creator BatchLocalRef, domain mismatch,
    //     ctor BufferTooSmall, requestId==0, LatchFault immutability.
    {
        // Ctor BufferTooSmall on nullptr or <80B buffer
        CommandBatchWriter nullWriter(nullptr, 1024u, initHdr);
        CHECK(nullWriter.HasError() && nullWriter.First().code == ContractError::BufferTooSmall);
        uint8_t shortBuf[40]{};
        CommandBatchWriter shortWriter(shortBuf, sizeof(shortBuf), initHdr);
        CHECK(shortWriter.HasError() && shortWriter.First().code == ContractError::BufferTooSmall &&
              shortWriter.First().requiredCapacity == kCommandBatchHeaderBytes &&
              shortWriter.First().availableCapacity == 40u);

        // Non-creator op referenced via BatchLocalRef must be rejected at BOTH writer and wire decoder!
        CommandBatchWriter ncWriter(buf, sizeof(buf), initHdr);
        CHECK(ncWriter.AppendCommand(CommandOpCode::SceneSetActive, TargetTag::Global, UINT32_MAX, 1u, nullptr, 0u));
        CHECK(!ncWriter.AppendCommand(CommandOpCode::ComponentSetEnabled, TargetTag::BatchLocalRef, 0u, 2u, nullptr,
                                      0u));
        CHECK(ncWriter.First().code == ContractError::InvalidHandle && ncWriter.First().opIndex == 2u);

        // Domain-disallowed op rejected (SceneSpawnEntity is FixedStep-only, rejected in UiIndependent)
        CommandBatchHeader uiHdr = initHdr;
        uiHdr.domain = RequestDomain::UiIndependent;
        CommandBatchWriter domWriter(buf, sizeof(buf), uiHdr);
        CHECK(!domWriter.AppendCommand(CommandOpCode::SceneSpawnEntity, TargetTag::Global, UINT32_MAX, 1u, nullptr,
                                       0u));
        CHECK(domWriter.First().code == ContractError::InvalidState);

        // Unknown opCode, requestId==0, null paramData with paramBytes>0, paramBytes < minParamBytes
        CommandBatchWriter wErr1(buf, sizeof(buf), initHdr);
        CHECK(!wErr1.AppendCommand(static_cast<CommandOpCode>(0x7777u), TargetTag::Global, UINT32_MAX, 1u, nullptr,
                                   0u));
        CHECK(wErr1.First().code == ContractError::IncompatibleContent);

        CommandBatchWriter wErr2(buf, sizeof(buf), initHdr);
        CHECK(!wErr2.AppendCommand(CommandOpCode::SceneSpawnEntity, TargetTag::Global, UINT32_MAX, 0u, nullptr, 0u));
        CHECK(wErr2.First().code == ContractError::InvalidArgument);

        CommandBatchWriter wErr3(buf, sizeof(buf), initHdr);
        CHECK(!wErr3.AppendCommand(CommandOpCode::VfxPlay, TargetTag::Global, UINT32_MAX, 1u, nullptr, 4u));
        CHECK(wErr3.First().code == ContractError::InvalidArgument);

        // LatchFault freezes writer and blocks subsequent valid commands without overwriting First()
        CommandBatchWriter wLatch(buf, sizeof(buf), initHdr);
        const FirstError customFault = FirstError::Make(ContractError::SingularMatrix, ErrorStage::BatchEncode, 1u);
        CHECK(wLatch.LatchFault(customFault));
        CHECK(!wLatch.AppendCommand(CommandOpCode::SceneSpawnEntity, TargetTag::Global, UINT32_MAX, 1u, nullptr, 0u));
        CHECK(wLatch.First() == customFault && wLatch.RecordCount() == 0u);

        // Build clean 2-op wire batch to test wire-level Round 7 rejections
        CommandBatchWriter cleanW(buf, sizeof(buf), initHdr);
        CHECK(cleanW.AppendCommand(CommandOpCode::SceneSetActive, TargetTag::Global, UINT32_MAX, 1u, nullptr, 0u));
        CHECK(cleanW.AppendCommand(CommandOpCode::SceneSetVisible, TargetTag::Global, UINT32_MAX, 2u, nullptr, 0u));
        const size_t cleanSize = cleanW.BytesWritten();
        CommandBatchHeader outHdr{};
        BatchQuotaCounters outCounters{};
        FirstError err{};
        CHECK(ValidateCommandBatchWire(buf, cleanSize, ctx, outHdr, outCounters, err));

        // Round 7: invalid expectedCtx (session=0 / programVersion=0 / reserved!=0) -> CrossContext!
        ExecutionContextIdentity badCtx = ctx;
        badCtx.session = 0u;
        CHECK(!ValidateCommandBatchWire(buf, cleanSize, badCtx, outHdr, outCounters, err) &&
              err.code == ContractError::CrossContext);
        badCtx = ctx;
        badCtx.programVersion = 0u;
        CHECK(!ValidateCommandBatchWire(buf, cleanSize, badCtx, outHdr, outCounters, err) &&
              err.code == ContractError::CrossContext);
        badCtx = ctx;
        badCtx.reserved = 1u;
        CHECK(!ValidateCommandBatchWire(buf, cleanSize, badCtx, outHdr, outCounters, err) &&
              err.code == ContractError::CrossContext);

        // Round 7: non-zero rec.flags (offset 80 + 9) -> InvalidEncoding!
        uint8_t mutWire[256]{};
        memcpy(mutWire, buf, cleanSize);
        mutWire[kCommandBatchHeaderBytes + 9u] = 0x01u;
        CHECK(!ValidateCommandBatchWire(mutWire, cleanSize, ctx, outHdr, outCounters, err) &&
              err.code == ContractError::InvalidEncoding && err.opIndex == 1u);

        // Non-creator BatchLocalRef crafted on wire (op 1 referencing non-creator op 0) -> InvalidHandle!
        memcpy(mutWire, buf, cleanSize);
        const size_t op1Off = kCommandBatchHeaderBytes + kCommandRecordHeaderBytes;
        mutWire[op1Off + 8u] = static_cast<uint8_t>(TargetTag::BatchLocalRef);
        WriteLe32(mutWire + op1Off + 24u, 0u);
        CHECK(!ValidateCommandBatchWire(mutWire, cleanSize, ctx, outHdr, outCounters, err) &&
              err.code == ContractError::InvalidHandle && err.opIndex == 2u);

        // Non-zero header flags -> InvalidEncoding!
        memcpy(mutWire, buf, cleanSize);
        mutWire[25u] = 1u;
        CHECK(!ValidateCommandBatchWire(mutWire, cleanSize, ctx, outHdr, outCounters, err) &&
              err.code == ContractError::InvalidEncoding);

        // Mismatched programVersion -> VersionMismatch!
        memcpy(mutWire, buf, cleanSize);
        WriteLe32(mutWire + 28u, ctx.programVersion + 1u);
        CHECK(!ValidateCommandBatchWire(mutWire, cleanSize, ctx, outHdr, outCounters, err) &&
              err.code == ContractError::VersionMismatch);

        // Disallowed AssetAsync batch domain -> InvalidArgument!
        memcpy(mutWire, buf, cleanSize);
        mutWire[24u] = static_cast<uint8_t>(RequestDomain::AssetAsync);
        CHECK(!ValidateCommandBatchWire(mutWire, cleanSize, ctx, outHdr, outCounters, err) &&
              err.code == ContractError::InvalidArgument);
    }
}

} // namespace

int main() {
    printf("=== NovaEngine P01 Presentation Common Protocol Tests ===\n");
    CHECK(p01_standalone_primitives_ok() == 1);
    CHECK(p01_standalone_identity_ok() == 1);
    CHECK(p01_standalone_tickets_ok() == 1);
    CHECK(p01_standalone_catalog_ok() == 1);
    CHECK(p01_standalone_commands_ok() == 1);
    CHECK(p01_standalone_contract_ok() == 1);
    CHECK(p01_interop_check::VerifyFoundationInterop() == 1);

    TestIdentityAndHandles();
    TestTicketsReceiptsAndLatch();
    TestNpacCatalogVectors();
    TestPrefabTreeNptrVector();
    TestNat2AndNsm1Vectors();
    TestNef1MicroVector();
    TestCommandTableAndQuotas();

    printf("=== P01 Summary: %d checks, %d failures (protocolDigest=0x%016llx, ops=%zu) ===\n",
           g_checks, g_failures, static_cast<unsigned long long>(kCommandProtocolDigest64), kCommandOpTableCount);
    return g_failures == 0 ? 0 : 1;
}
