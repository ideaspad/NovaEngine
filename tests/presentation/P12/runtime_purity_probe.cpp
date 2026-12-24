#include "data/nef1_format.hpp"
#include "vfx_cpu_runtime.hpp"
#include "vfx_plan.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <type_traits>

#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::vfx;

// Compile-time NEF1 protocol & layout invariants (zero-STL, runtime-only linkage).
static_assert(kNef1BodyVersion == 1u);
static_assert(kNef1HeaderBytes == 144u);
static_assert(kNef1SourceSchema == 2u);
static_assert(kNbl1EnvelopeBytes == 4u);
static_assert(kNef1SectionCount == 9u);
static_assert(kNef1RowBytesG == 24u && kNef1RowBytesN == 80u && kNef1RowBytesB == 16u);
static_assert(kNef1RowBytesE == 16u && kNef1RowBytesK == 8u && kNef1RowBytesO == 32u);
static_assert(kNef1RowBytesH == 24u && kNef1RowBytesD == 16u && kNef1RowBytesV == 40u);
static_assert(kNef1MaxNodes == 16u && kNef1MaxBurstsPerNode == 8u && kNef1MaxCurveKeys == 8u);
static_assert(kNef1MaxOutputsPerNode == 4u && kNef1MaxCascadeDepth == 2u);
static_assert(kNef1MaxParentEventsPerStep == 64u && kNef1MaxScriptCommandsPerStep == 64u);
static_assert(kNef1MaxSourceBytes == 256u * 1024u && kNef1NsPerSecond == UINT64_C(1000000000));

static_assert((Nef1Path_Cpu & Nef1Path_Analytic) == 0u && (Nef1Path_Cpu & Nef1Path_Compute) == 0u &&
              (Nef1Path_Analytic & Nef1Path_Compute) == 0u);
static_assert(Nef1Path_AllKnown == (Nef1Path_Cpu | Nef1Path_Analytic | Nef1Path_Compute));
static_assert(Nef1Feature_AllKnown ==
              (Nef1Feature_AlphaCurve | Nef1Feature_SpeedLimit | Nef1Feature_DeathInherit | Nef1Feature_TrailHistory));
static_assert(Nef1Need_AllKnown ==
              (Nef1Need_BirthIdTime | Nef1Need_MotionInit | Nef1Need_ParentDeathSnapshot | Nef1Need_TrailHistory));
static_assert(Nef1HistoryFlag_AllKnown == Nef1HistoryFlag_KeepTail);

static_assert(sizeof(Nef1ClockKind) == 1u && sizeof(Nef1RecoveryPolicy) == 1u && sizeof(Nef1SimMode) == 1u);
static_assert(sizeof(Nef1SpaceKind) == 1u && sizeof(Nef1OutputKind) == 1u && sizeof(Nef1CatalogKind) == 2u);
static_assert(sizeof(VfxSelectedPath) == 1u && sizeof(VfxExclusionReason) == 1u);
static_assert(sizeof(VfxOutputViewKind) == 1u && sizeof(VfxEmptyViewReason) == 1u);
static_assert(sizeof(VfxStepCmdKind) == 1u);

static_assert(sizeof(Sha256Digest) == 32u && std::is_trivially_copyable_v<Sha256Digest> &&
              std::is_standard_layout_v<Sha256Digest>);
static_assert(sizeof(Nef1SectionRange) == 8u && std::is_trivially_copyable_v<Nef1SectionRange> &&
              std::is_standard_layout_v<Nef1SectionRange>);
static_assert(sizeof(Nef1RowSpan) == 8u && std::is_trivially_copyable_v<Nef1RowSpan> &&
              std::is_standard_layout_v<Nef1RowSpan>);
static_assert(std::is_trivially_copyable_v<Nef1Header> && std::is_standard_layout_v<Nef1Header>);
static_assert(std::is_trivially_copyable_v<Nef1GroupRow> && std::is_standard_layout_v<Nef1GroupRow>);
static_assert(std::is_trivially_copyable_v<Nef1NodeRow> && std::is_standard_layout_v<Nef1NodeRow>);
static_assert(std::is_trivially_copyable_v<Nef1BurstRow> && std::is_standard_layout_v<Nef1BurstRow>);
static_assert(std::is_trivially_copyable_v<Nef1DeathEdgeRow> && std::is_standard_layout_v<Nef1DeathEdgeRow>);
static_assert(std::is_trivially_copyable_v<Nef1AlphaKeyRow> && std::is_standard_layout_v<Nef1AlphaKeyRow>);
static_assert(std::is_trivially_copyable_v<Nef1OutputRow> && std::is_standard_layout_v<Nef1OutputRow>);
static_assert(std::is_trivially_copyable_v<Nef1HistoryRow> && std::is_standard_layout_v<Nef1HistoryRow>);
static_assert(std::is_trivially_copyable_v<Nef1DepRow> && std::is_standard_layout_v<Nef1DepRow>);
static_assert(std::is_trivially_copyable_v<Nef1VariantRow> && std::is_standard_layout_v<Nef1VariantRow>);
static_assert(std::is_trivially_copyable_v<Nef1TimedWindow> && std::is_standard_layout_v<Nef1TimedWindow>);
static_assert(std::is_trivially_copyable_v<VfxAnchorSample> && std::is_standard_layout_v<VfxAnchorSample>);
static_assert(std::is_trivially_copyable_v<VfxQuadInstanceCpu> && std::is_standard_layout_v<VfxQuadInstanceCpu>);
static_assert(std::is_trivially_copyable_v<VfxTrailPointCpu> && std::is_standard_layout_v<VfxTrailPointCpu>);
static_assert(std::is_trivially_copyable_v<VfxDirectDrawViewDesc> && std::is_standard_layout_v<VfxDirectDrawViewDesc>);
static_assert(std::is_trivially_copyable_v<VfxIndirectDrawViewDesc> &&
              std::is_standard_layout_v<VfxIndirectDrawViewDesc>);
static_assert(std::is_trivially_copyable_v<VfxOutputViewCommonKey> &&
              std::is_standard_layout_v<VfxOutputViewCommonKey>);
static_assert(std::is_trivially_copyable_v<VfxOutputExtractionView> &&
              std::is_standard_layout_v<VfxOutputExtractionView>);
static_assert(std::is_trivially_copyable_v<VfxCompletionSummary> && std::is_standard_layout_v<VfxCompletionSummary>);
static_assert(std::is_trivially_copyable_v<VfxCpuParticle> && std::is_standard_layout_v<VfxCpuParticle>);
static_assert(std::is_trivially_copyable_v<VfxFrozenDeathSnapshot> &&
              std::is_standard_layout_v<VfxFrozenDeathSnapshot>);
static_assert(std::is_trivially_copyable_v<VfxCpuCascadeStats> && std::is_standard_layout_v<VfxCpuCascadeStats>);
static_assert(std::is_trivially_copyable_v<VfxNodeRuntimeSnapshot> &&
              std::is_standard_layout_v<VfxNodeRuntimeSnapshot>);
static_assert(std::is_trivially_copyable_v<VfxCpuRuntimeOverrides> &&
              std::is_standard_layout_v<VfxCpuRuntimeOverrides>);
static_assert(std::is_trivially_copyable_v<VfxCpuExecutionTelemetry> &&
              std::is_standard_layout_v<VfxCpuExecutionTelemetry>);

// Non-copyable / move-only ownership invariants for heap-owning runtime types.
static_assert(!std::is_copy_constructible_v<Nef1Plan> && std::is_move_constructible_v<Nef1Plan>);
static_assert(!std::is_copy_constructible_v<VfxRecoveryInputLog> && std::is_move_constructible_v<VfxRecoveryInputLog>);
static_assert(!std::is_copy_constructible_v<VfxRateDistanceSim> && std::is_move_constructible_v<VfxRateDistanceSim>);
static_assert(!std::is_copy_constructible_v<VfxCpuEffectInstance> && std::is_move_constructible_v<VfxCpuEffectInstance>);

static_assert(VfxCpuRuntimeOverrides{}.IsDefault());
static_assert(VfxAnchorPath::kStep == UINT64_C(1000000000) && VfxAnchorPath::kMaxSegments == 128u);
static_assert(VfxDrainLatchState::kReceiptRingCap == 16u);
static_assert(kVfxRngChanLifetime == 1u && kVfxRngChanCurveCustom0 == 41u);

} // namespace

int main() {
    using namespace nova;
    using namespace nova::vfx;

    uint32_t checks = 0u;

    // Verify pure runtime linkage (nova_vfx_cpu + nova_vfx_plan + nova_foundation + nova_rhi ONLY).
    // Must NOT reference or link any host JSON parser or NEF1 compiler symbols.
    const uint32_t rngWords[7] = {1u, 0u, 7u, 0u, 0u, 0u, 1u};
    const uint32_t rngOut = VfxChannelRngWords(rngWords);
    if (rngOut != 0x937b451du || VfxChannelRngWord(1u, 7u, 0u, kVfxRngChanLifetime) != 0x937b451du) {
        fprintf(stderr, "purity probe RNG mismatch: 0x%08x\n", rngOut);
        return 1;
    }
    ++checks;

    const float rngF = VfxChannelRngFloat01(1u, 7u, 0u, kVfxRngChanLifetime);
    if (!(rngF >= 0.0f && rngF < 1.0f)) {
        fprintf(stderr, "purity probe RNG float out of [0,1): %f\n", static_cast<double>(rngF));
        return 2;
    }
    ++checks;

    uint64_t parsedGuid = 0u;
    if (!ParseNef1GuidHex16(StringView("ab00000000000001"), parsedGuid) ||
        parsedGuid != UINT64_C(0xab00000000000001) ||
        ParseNef1GuidHex16(StringView("0000000000000000"), parsedGuid) ||
        ParseNef1GuidHex16(StringView("AB00000000000001"), parsedGuid)) {
        fprintf(stderr, "purity probe GUID hex16 check failed\n");
        return 3;
    }
    ++checks;

    uint64_t stepQ = 0u;
    uint32_t stepR = 0u;
    if (!CheckedTimeNsDivMod(UINT64_C(1000000000), 60u, stepQ, stepR) || stepQ != 60u || stepR != 0u ||
        CheckedTimeNsDivMod(UINT64_C(1000000000), 0u, stepQ, stepR)) {
        fprintf(stderr, "purity probe CheckedTimeNsDivMod check failed\n");
        return 4;
    }
    ++checks;

    if (Nef1BurstLayoutDigest().IsZero() || Nef1TimedLayoutDigest().IsZero() ||
        Nef1BurstLayoutDigest() == Nef1TimedLayoutDigest()) {
        fprintf(stderr, "purity probe layout digests invalid\n");
        return 5;
    }
    ++checks;

    VfxDrainLatchState latch{};
    latch.Initialize(7u, 99u, 3u, 1u);
    latch.LatchGroupDrained(0u, 12u);
    if (!latch.AllGroupsLatched() || latch.MaxLatchedStep() != 12u) {
        fprintf(stderr, "purity probe drain latch failed\n");
        return 6;
    }
    latch.Cancel();
    if (latch.TryEnqueueReceipt(0u, 1u, 16u) && latch.PollQueuedReceipts()) {
        fprintf(stderr, "purity probe canceled drain latch must not dispatch\n");
        return 7;
    }
    ++checks;

    HeapAllocator heap;
    const uint8_t bogus[8] = {'B', 'A', 'D', '!', 0, 0, 0, 0};
    Nef1Diagnostic diag{};
    Result<Nef1Plan> r = ValidateAndReadNef1Envelope(Span<const uint8_t>(bogus, 8u), heap.Context(), nullptr, &diag);
    if (r.IsOk() || diag.stage != Nef1DiagStage::Envelope) {
        fprintf(stderr, "purity probe expected envelope rejection\n");
        return 8;
    }
    ++checks;

    printf("nova_p12_runtime_purity_probe PASS (rng=0x%08x, checks=%u)\n", rngOut, checks);
    return 0;
}
