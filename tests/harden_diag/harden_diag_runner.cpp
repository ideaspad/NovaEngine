#include <float.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "diagnostics.hpp"
#include "hash/hash.hpp"
#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::diag;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* label) noexcept {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        printf("FAIL: %s\n", label);
    }
}

bool ContainsSubstring(StringView haystack, const char* needle) noexcept {
    if (needle == nullptr || needle[0] == '\0') {
        return true;
    }
    const size_t needleLen = strlen(needle);
    if (haystack.Data() == nullptr || needleLen > haystack.Size()) {
        return false;
    }
    for (size_t i = 0; i + needleLen <= haystack.Size(); ++i) {
        if (memcmp(haystack.Data() + i, needle, needleLen) == 0) {
            return true;
        }
    }
    return false;
}

// Canonical streaming FNV-1a 64-bit hasher for bit-exact cross-target snapshot fingerprinting.
// Encodes explicit little-endian integers and IEEE-754 bit patterns without struct padding.
class CanonicalHasher {
public:
    void MixU8(uint8_t value) noexcept {
        m_hash ^= static_cast<uint64_t>(value);
        m_hash *= kFnvPrime64;
    }

    void MixBool(bool value) noexcept { MixU8(value ? 1u : 0u); }

    void MixU32(uint32_t value) noexcept {
        for (uint32_t i = 0; i < 4u; ++i) {
            MixU8(static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu));
        }
    }

    void MixI32(int32_t value) noexcept { MixU32(static_cast<uint32_t>(value)); }

    void MixU64(uint64_t value) noexcept {
        for (uint32_t i = 0; i < 8u; ++i) {
            MixU8(static_cast<uint8_t>((value >> (i * 8u)) & 0xFFu));
        }
    }

    void MixF32(float value) noexcept {
        if (value == 0.0f) {
            value = 0.0f; // Normalize -0.0f to +0.0f
        }
        uint32_t bits = 0;
        memcpy(&bits, &value, sizeof(bits));
        MixU32(bits);
    }

    void MixF64(double value) noexcept {
        if (value == 0.0) {
            value = 0.0; // Normalize -0.0 to +0.0
        }
        uint64_t bits = 0;
        memcpy(&bits, &value, sizeof(bits));
        MixU64(bits);
    }

    void MixBytes(const char* data, size_t len) noexcept {
        MixU64(static_cast<uint64_t>(len));
        if (data == nullptr) {
            return;
        }
        for (size_t i = 0; i < len; ++i) {
            MixU8(static_cast<uint8_t>(data[i]));
        }
    }

    void MixCString(const char* str) noexcept {
        if (str == nullptr) {
            MixBytes(nullptr, 0);
            return;
        }
        MixBytes(str, strlen(str));
    }

    void MixMetricValue(const MetricValue& mv) noexcept {
        MixU8(static_cast<uint8_t>(mv.state));
        MixU8(static_cast<uint8_t>(mv.reason));
        MixF64(mv.value);
        MixU64(mv.sampleCount);
    }

    void MixHistogram(const Histogram& h) noexcept {
        MixU64(h.Count());
        MixU64(h.InvalidCount());
        for (size_t i = 0; i < Histogram::kBucketCount; ++i) {
            MixU64(h.BucketCountAt(i));
        }
        MixMetricValue(h.Min());
        MixMetricValue(h.Max());
        MixMetricValue(h.P50());
        MixMetricValue(h.P95());
        MixMetricValue(h.P99());
    }

    [[nodiscard]] uint64_t Finish() const noexcept { return m_hash; }

private:
    uint64_t m_hash = kFnvOffsetBasis64;
};

// Fault-injecting IAllocator wrapping Foundation's HeapAllocator.
// Used to prove zero leaks on partial init OOM and zero allocations on hot paths.
class FaultInjectingAllocator final : public IAllocator {
public:
    FaultInjectingAllocator() noexcept : m_instanceId(NextAllocatorInstanceId()) {}

    [[nodiscard]] uint64_t InstanceId() const noexcept override { return m_instanceId; }
    [[nodiscard]] AllocatorContext Context() noexcept { return MakeAllocatorContext(*this); }

    void ArmFailAt(uint64_t allocNumber1Based) noexcept {
        m_failAtAlloc = allocNumber1Based;
        m_attemptIndex = 0;
    }

    void ClearFault() noexcept {
        m_failAtAlloc = 0;
        m_attemptIndex = 0;
    }

    [[nodiscard]] void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        ++m_attemptIndex;
        if (m_failAtAlloc != 0 && m_attemptIndex == m_failAtAlloc) {
            ++m_injectedFailures;
            return nullptr;
        }
        return m_backing.Allocate(sizeBytes, alignment);
    }

    [[nodiscard]] bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        return m_backing.Deallocate(ptr, sizeBytes, alignment);
    }

    [[nodiscard]] uint64_t ActiveCount() const noexcept { return m_backing.ActiveCount(); }
    [[nodiscard]] uint64_t ActiveBytes() const noexcept { return m_backing.ActiveBytes(); }
    [[nodiscard]] uint64_t TotalAllocationCount() const noexcept { return m_backing.TotalAllocationCount(); }
    [[nodiscard]] uint64_t TotalDeallocationCount() const noexcept { return m_backing.TotalDeallocationCount(); }
    [[nodiscard]] uint64_t InvalidDeallocationCount() const noexcept { return m_backing.InvalidDeallocationCount(); }
    [[nodiscard]] uint64_t CrossContextDeallocationCount() const noexcept {
        return m_backing.CrossContextDeallocationCount();
    }
    [[nodiscard]] uint64_t InjectedFailures() const noexcept { return m_injectedFailures; }

private:
    HeapAllocator m_backing{};
    uint64_t m_instanceId = 0;
    uint64_t m_failAtAlloc = 0;
    uint64_t m_attemptIndex = 0;
    uint64_t m_injectedFailures = 0;
};

struct DeterministicClock {
    uint64_t nowNs = 0;
    uint64_t stepNs = 100000u; // 0.1 ms
    uint64_t calls = 0;
};

[[maybe_unused]] uint64_t StepDeterministicClock(void* userData) noexcept {
    DeterministicClock* clk = static_cast<DeterministicClock*>(userData);
    ++clk->calls;
    const uint64_t current = clk->nowNs;
    clk->nowNs += clk->stepNs;
    return current;
}

struct BuggyReclaimState {
    uint64_t actualFreeBytes = 0;
    uint64_t fakeClaimBytes = 0;
    uint64_t pendingFenceBytes = 0;
};

ReclaimCallbackResult BuggyOverclaimingReclaim(void* userData, const ReclaimRequest& req,
                                               MemoryTagRegistry& registry) noexcept {
    (void)req;
    BuggyReclaimState* st = static_cast<BuggyReclaimState*>(userData);
    ReclaimCallbackResult res{};
    res.requestedReleaseBytes = st->fakeClaimBytes;
    if (st->actualFreeBytes > 0) {
        (void)registry.RecordFree(MemoryTag::Asset, st->actualFreeBytes);
    }
    if (st->pendingFenceBytes > 0) {
        (void)registry.MarkPendingFence(MemoryTag::Asset, st->pendingFenceBytes);
    }
    // Intentionally over-report reclaimedNowBytes (including pendingFenceBytes) to test clamping.
    res.reclaimedNowBytes = st->fakeClaimBytes;
    res.pendingFenceBytes = st->pendingFenceBytes;
    res.status = ErrorCode::Ok;
    return res;
}

// ============================================================================
// Group 1: Counter Overflow, Arithmetic Saturation & Capacity Guards
// ============================================================================
uint64_t TestG1CounterOverflowAndSaturation() {
    CanonicalHasher h;

    // 1.1 Histogram bucket boundary monotonicity across all 385 buckets + overflow saturation.
    uint64_t prevUpper = 0;
    for (size_t b = 0; b < Histogram::kBucketCount; ++b) {
        const uint64_t upper = Histogram::BucketUpperBoundMicros(b);
        if (b > 0) {
            Check(upper > prevUpper, "G1 Histogram bucket upper bounds strictly increasing");
        }
        if (b < Histogram::kBucketCount - 1) {
            Check(Histogram::BucketForMicros(upper) == b, "G1 Histogram BucketForMicros(upper) maps to exact bucket");
        }
        prevUpper = upper;
    }
    const uint64_t maxNonOverflow = (UINT64_C(32) << Histogram::kOctaves) - 1u;
    Check(Histogram::BucketForMicros(maxNonOverflow) == Histogram::kBucketCount - 2u,
          "G1 Histogram max non-overflow micros maps to penultimate bucket");
    Check(Histogram::BucketForMicros(maxNonOverflow + 1u) == Histogram::kBucketCount - 1u,
          "G1 Histogram first overflow micros maps to overflow bucket");
    Check(Histogram::BucketForMicros(UINT64_MAX) == Histogram::kBucketCount - 1u,
          "G1 Histogram UINT64_MAX maps cleanly to overflow bucket");
    Check(Histogram::BucketUpperBoundMicros(Histogram::kBucketCount + 99u) == (UINT64_C(32) << Histogram::kOctaves),
          "G1 Histogram out-of-range BucketUpperBoundMicros safely clamped");

    // 1.2 Histogram uint32_t per-bucket saturation via 33 doublings (no wraparound to 0).
    Histogram sat;
    Check(sat.RecordMicros(1000u), "G1 Histogram seed 1000us sample");
    const size_t satBucket = Histogram::BucketForMicros(1000u);
    for (int i = 0; i < 33; ++i) {
        Histogram copy = sat;
        sat.Merge(copy);
    }
    Check(sat.BucketCountAt(satBucket) == UINT32_MAX, "G1 Histogram bucket saturates at UINT32_MAX via Merge");
    Check(sat.Count() == (UINT64_C(1) << 33u), "G1 Histogram total 64-bit count tracks beyond UINT32_MAX");
    // One more RecordMicros into saturated bucket MUST stay UINT32_MAX (never wrap to 0).
    Check(sat.RecordMicros(1000u), "G1 Histogram RecordMicros into saturated bucket succeeds");
    Check(sat.BucketCountAt(satBucket) == UINT32_MAX, "G1 Histogram RecordMicros keeps bucket saturated at UINT32_MAX");
    const MetricValue satP99 = sat.P99();
    Check(satP99.IsAvailable() && fabs(satP99.value - 1.0) < 0.01,
          "G1 Histogram Percentile remains bounded & available when bucket saturated");
    Check(sat.BucketCountAt(Histogram::kBucketCount) == 0u, "G1 Histogram out-of-bounds BucketCountAt returns 0");
    h.MixHistogram(sat);

    // 1.3 Histogram RecordMs malformed inputs & clamping + invalid Percentile bounds.
    Histogram badHist;
    Check(!badHist.RecordMs(-1e-9), "G1 Histogram rejects tiny negative ms");
    Check(!badHist.RecordMs(-1.0), "G1 Histogram rejects -1.0 ms");
    Check(!badHist.RecordMs(-DBL_MAX), "G1 Histogram rejects -DBL_MAX");
    Check(!badHist.RecordMs(static_cast<double>(NAN)), "G1 Histogram rejects NaN");
    Check(!badHist.RecordMs(static_cast<double>(INFINITY)), "G1 Histogram rejects +Inf");
    Check(!badHist.RecordMs(-static_cast<double>(INFINITY)), "G1 Histogram rejects -Inf");
    Check(badHist.InvalidCount() == 6u && badHist.Count() == 0u, "G1 Histogram counts 6 invalid samples, 0 valid");
    Check(badHist.RecordMs(-0.0), "G1 Histogram accepts -0.0 as 0 us");
    Check(badHist.RecordMs(DBL_MAX), "G1 Histogram clamps finite DBL_MAX safely without UB");
    Check(badHist.Count() == 2u && badHist.Min().value == 0.0, "G1 Histogram tracks min=0 after clamp");
    Check(badHist.BucketCountAt(Histogram::kBucketCount - 1u) == 1u,
          "G1 Histogram clamped DBL_MAX lands in overflow bucket");

    Check(!badHist.Percentile(-0.01).IsAvailable(), "G1 Histogram rejects percentile < 0");
    Check(!badHist.Percentile(100.01).IsAvailable(), "G1 Histogram rejects percentile > 100");
    Check(!badHist.Percentile(static_cast<double>(NAN)).IsAvailable(), "G1 Histogram rejects NaN percentile");
    Check(!badHist.Percentile(static_cast<double>(INFINITY)).IsAvailable(), "G1 Histogram rejects +Inf percentile");
    Check(!badHist.Percentile(-static_cast<double>(INFINITY)).IsAvailable(), "G1 Histogram rejects -Inf percentile");
    Check(badHist.Percentile(0.0).IsAvailable() && badHist.Percentile(0.0).value == badHist.Min().value,
          "G1 Histogram Percentile(0.0) == Min()");
    Check(badHist.Percentile(100.0).IsAvailable() && badHist.Percentile(100.0).value == badHist.Max().value,
          "G1 Histogram Percentile(100.0) == Max()");
    h.MixHistogram(badHist);

    // 1.4 MemoryTagRegistry uint64_t overflow, underflow, pending-fence & GPU isolation guards.
    MemoryTagRegistry mem;
    Check(mem.RecordAlloc(MemoryTag::Count, 16u) == ErrorCode::InvalidArgument, "G1 MemTag rejects MemoryTag::Count");
    Check(mem.RecordAlloc(static_cast<MemoryTag>(255u), 16u) == ErrorCode::InvalidArgument,
          "G1 MemTag rejects out-of-range enum cast");
    Check(mem.RecordFree(MemoryTag::Count, 16u) == ErrorCode::InvalidArgument, "G1 MemTag free rejects invalid tag");
    Check(mem.MarkPendingFence(MemoryTag::Count, 16u) == ErrorCode::InvalidArgument,
          "G1 MemTag MarkPendingFence rejects invalid tag");
    Check(mem.OnFenceCompleted(MemoryTag::Count, 16u) == ErrorCode::InvalidArgument,
          "G1 MemTag OnFenceCompleted rejects invalid tag");
    Check(!mem.VerifyBalance(MemoryTag::Count), "G1 MemTag VerifyBalance invalid tag == false");

    // Single-tag overflow near UINT64_MAX.
    Check(mem.RecordAlloc(MemoryTag::Core, UINT64_MAX - 100u) == ErrorCode::Ok,
          "G1 MemTag alloc UINT64_MAX - 100 succeeds");
    Check(mem.RecordAlloc(MemoryTag::Core, 101u) == ErrorCode::Overflow,
          "G1 MemTag single-tag alloc overflow rejected with Overflow");
    Check(mem.TagStats(MemoryTag::Core).liveBytes == UINT64_MAX - 100u &&
                  mem.TagStats(MemoryTag::Core).failureCount == 1u,
          "G1 MemTag single-tag overflow leaves liveBytes intact & increments failureCount");

    // Cross-tag global CPU sum overflow (Tag Scene alone wouldn't overflow, global CPU sum would!).
    Check(mem.RecordAlloc(MemoryTag::Scene, 200u) == ErrorCode::Overflow,
          "G1 MemTag cross-tag global CPU overflow rejected with Overflow");
    Check(mem.TagStats(MemoryTag::Scene).liveBytes == 0u && mem.TagStats(MemoryTag::Scene).failureCount == 1u,
          "G1 MemTag cross-tag overflow leaves Scene untouched & counts failure");

    // GPU estimate ledger is isolated from CPU ledger: can independently approach UINT64_MAX.
    Check(mem.RecordAlloc(MemoryTag::RHI_GPU_Est, UINT64_MAX - 64u) == ErrorCode::Ok,
          "G1 MemTag GPU ledger independent of near-max CPU ledger");
    Check(mem.RecordAlloc(MemoryTag::RHI_GPU_Est, 65u) == ErrorCode::Overflow,
          "G1 MemTag GPU ledger rejects own overflow");
    Check(mem.VerifyAllBalances(), "G1 MemTag balances hold after overflow rejections");

    // Pending fence overflow & underflow & pinned-free rejection.
    Check(mem.MarkPendingFence(MemoryTag::Core, 1000u) == ErrorCode::Ok, "G1 MemTag mark 1000 pending fence");
    Check(mem.MarkPendingFence(MemoryTag::Core, UINT64_MAX) == ErrorCode::InvalidState,
          "G1 MemTag pending fence UINT64_MAX overflow rejected");
    Check(mem.RecordFree(MemoryTag::Core, UINT64_MAX - 500u) == ErrorCode::InvalidState,
          "G1 MemTag RecordFree encroaching on pendingFenceBytes rejected");
    Check(mem.OnFenceCompleted(MemoryTag::Core, 1001u) == ErrorCode::InvalidState,
          "G1 MemTag OnFenceCompleted > pendingFenceBytes rejected");
    Check(mem.OnFenceCompleted(MemoryTag::Core, 1000u) == ErrorCode::Ok, "G1 MemTag OnFenceCompleted exact drains");
    Check(mem.RecordFree(MemoryTag::Core, UINT64_MAX - 1100u) == ErrorCode::Ok, "G1 MemTag free remaining Core bytes");
    Check(mem.TagStats(MemoryTag::Core).liveBytes == 0u &&
                  mem.TagStats(MemoryTag::Core).freedBytesTotal == UINT64_MAX - 100u,
          "G1 MemTag Core drains to 0 live with exact freedBytesTotal");
    Check(mem.RecordFree(MemoryTag::Core, 1u) == ErrorCode::InvalidState, "G1 MemTag free from 0 live rejected");
    Check(mem.VerifyAllBalances(), "G1 MemTag balances hold after full drain");

    // MemoryPressureController overflow & misconfigured & buggy-callback clamp guards.
    mem.Reset();
    MemoryPressureController ctrl;
    Check(ctrl.Configure(MemoryBudgetConfig{0u, 1024u}) == ErrorCode::InvalidArgument,
          "G1 MemCtrl rejects softThreshold == 0");
    Check(ctrl.Configure(MemoryBudgetConfig{1024u, 0u}) == ErrorCode::InvalidArgument,
          "G1 MemCtrl rejects hardThreshold == 0");
    Check(ctrl.Configure(MemoryBudgetConfig{2048u, 1024u}) == ErrorCode::InvalidArgument,
          "G1 MemCtrl rejects soft > hard");
    ReclaimPassSummary uncfgSummary{};
    Check(ctrl.EvaluateAndReclaim(mem, uncfgSummary) == ErrorCode::InvalidState,
          "G1 MemCtrl EvaluateAndReclaim before Configure returns InvalidState");
    Check(ctrl.Configure(MemoryBudgetConfig{4096u, 8192u}) == ErrorCode::Ok, "G1 MemCtrl valid configure");
    Check(ctrl.RegisterCallback(MemoryTag::Asset, 1, "null_cb", nullptr, nullptr) == ErrorCode::InvalidArgument,
          "G1 MemCtrl rejects null callback");
    Check(ctrl.RegisterCallback(MemoryTag::Count, 1, "bad_tag", &BuggyOverclaimingReclaim, nullptr) ==
                  ErrorCode::InvalidArgument,
          "G1 MemCtrl rejects invalid tag callback");

    Check(mem.RecordAlloc(MemoryTag::Asset, 6000u) == ErrorCode::Ok, "G1 MemCtrl alloc 6000 into Soft pressure");
    Check(!ctrl.CanAdmitNonCriticalAllocation(mem, UINT64_MAX),
          "G1 MemCtrl CanAdmitNonCriticalAllocation rejects UINT64_MAX without wrap");
    Check(ctrl.CanAdmitNonCriticalAllocation(mem, 2192u), "G1 MemCtrl exact hard threshold fit admitted");
    Check(!ctrl.CanAdmitNonCriticalAllocation(mem, 2193u), "G1 MemCtrl 1 byte over hard threshold rejected");

    BuggyReclaimState buggy{};
    buggy.actualFreeBytes = 1000u;
    buggy.pendingFenceBytes = 2000u;
    buggy.fakeClaimBytes = 5000u; // Overclaims 5000 when only 1000 actually freed
    Check(ctrl.RegisterCallback(MemoryTag::Asset, 1, "buggy_overclaim", &BuggyOverclaimingReclaim, &buggy) ==
                  ErrorCode::Ok,
          "G1 MemCtrl register buggy callback");
    ReclaimPassSummary clampSummary{};
    Check(ctrl.EvaluateAndReclaim(mem, clampSummary) == ErrorCode::Ok, "G1 MemCtrl evaluate runs buggy callback");
    Check(clampSummary.totalReclaimedNowBytes == 1000u,
          "G1 MemCtrl clamps overclaimed reclaimedNowBytes to actual reduction (1000)");
    Check(clampSummary.cpuLiveAfterBytes == 5000u && clampSummary.cpuPendingFenceAfterBytes == 2000u,
          "G1 MemCtrl live & pendingFence accounting exact after clamp");
    h.MixU64(clampSummary.totalReclaimedNowBytes);
    h.MixU64(clampSummary.cpuLiveAfterBytes);
    h.MixU64(clampSummary.cpuPendingFenceAfterBytes);

    // Callback table capacity exhaustion (kMaxCallbacks == 32).
    ctrl.ClearCallbacks();
    for (size_t i = 0; i < MemoryPressureController::kMaxCallbacks; ++i) {
        Check(ctrl.RegisterCallback(MemoryTag::Asset, static_cast<int32_t>(i), "cb", &BuggyOverclaimingReclaim,
                                    &buggy) == ErrorCode::Ok,
              "G1 MemCtrl fill callback slot");
    }
    Check(ctrl.RegisterCallback(MemoryTag::Asset, 99, "overflow_cb", &BuggyOverclaimingReclaim, &buggy) ==
                  ErrorCode::OutOfCapacity,
          "G1 MemCtrl 33rd callback returns OutOfCapacity");

    // 1.4b Round 7 MemoryPressureHysteresis, ClassifyPressureWithHysteresis & enum guards.
    Check(IsValidPressureLevel(PressureLevel::Normal) && IsValidPressureLevel(PressureLevel::Soft) &&
                  IsValidPressureLevel(PressureLevel::Hard) &&
                  !IsValidPressureLevel(static_cast<PressureLevel>(99u)),
          "G1 R7 IsValidPressureLevel accepts Normal/Soft/Hard and rejects out-of-range");
    Check(strcmp(PressureLevelName(PressureLevel::Normal), "Normal") == 0 &&
                  strcmp(PressureLevelName(PressureLevel::Soft), "Soft") == 0 &&
                  strcmp(PressureLevelName(PressureLevel::Hard), "Hard") == 0 &&
                  strcmp(PressureLevelName(static_cast<PressureLevel>(99u)), "Unknown") == 0,
          "G1 R7 PressureLevelName returns exact strings and Unknown for invalid enum");

    const MemoryPressureHysteresisConfig validHyst{4000u, 3000u, 8000u, 6000u};
    Check(IsValidPressureHysteresisConfig(validHyst), "G1 R7 strict dual-threshold hysteresis config valid");
    Check(IsValidPressureHysteresisConfig(MemoryPressureHysteresisConfig{4000u, 4000u, 8000u, 8000u}) &&
                  IsValidPressureHysteresisConfig(MemoryPressureHysteresisConfig{4000u, 4000u, 4000u, 4000u}) &&
                  IsValidPressureHysteresisConfig(MemoryPressureHysteresisConfig{4000u, 3000u, 8000u, 3000u}),
          "G1 R7 equal-boundary hysteresis configs accepted");

    const MemoryPressureHysteresisConfig badHystConfigs[8] = {
            {0u, 3000u, 8000u, 6000u},    // softEnter == 0
            {4000u, 0u, 8000u, 6000u},    // softExit == 0
            {4000u, 3000u, 0u, 6000u},    // hardEnter == 0
            {4000u, 3000u, 8000u, 0u},    // hardExit == 0
            {3000u, 3001u, 8000u, 6000u}, // softExit > softEnter
            {4000u, 3000u, 8000u, 8001u}, // hardExit > hardEnter
            {9000u, 3000u, 8000u, 6000u}, // softEnter > hardEnter
            {5000u, 4500u, 8000u, 4000u}, // softExit > hardExit
    };
    for (const MemoryPressureHysteresisConfig& badCfg : badHystConfigs) {
        Check(!IsValidPressureHysteresisConfig(badCfg), "G1 R7 invalid hysteresis config rejected");
        Check(ClassifyPressureWithHysteresis(PressureLevel::Hard, UINT64_MAX, badCfg) == PressureLevel::Normal,
              "G1 R7 ClassifyPressureWithHysteresis fails closed to Normal on invalid config");
    }

    // Pure transition matrix across exact boundary thresholds + invalid currentLevel fallback.
    Check(ClassifyPressureWithHysteresis(PressureLevel::Normal, 3999u, validHyst) == PressureLevel::Normal &&
                  ClassifyPressureWithHysteresis(PressureLevel::Normal, 4000u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Normal, 7999u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Normal, 8000u, validHyst) == PressureLevel::Hard &&
                  ClassifyPressureWithHysteresis(PressureLevel::Normal, UINT64_MAX, validHyst) == PressureLevel::Hard,
          "G1 R7 hysteresis transitions from Normal exact (including Normal->Hard jump)");
    Check(ClassifyPressureWithHysteresis(PressureLevel::Soft, 2999u, validHyst) == PressureLevel::Normal &&
                  ClassifyPressureWithHysteresis(PressureLevel::Soft, 3000u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Soft, 3999u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Soft, 7999u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Soft, 8000u, validHyst) == PressureLevel::Hard,
          "G1 R7 hysteresis transitions from Soft hold deadband [3000..7999] without chatter");
    Check(ClassifyPressureWithHysteresis(PressureLevel::Hard, 6000u, validHyst) == PressureLevel::Hard &&
                  ClassifyPressureWithHysteresis(PressureLevel::Hard, 7999u, validHyst) == PressureLevel::Hard &&
                  ClassifyPressureWithHysteresis(PressureLevel::Hard, 5999u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Hard, 3000u, validHyst) == PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(PressureLevel::Hard, 2999u, validHyst) == PressureLevel::Normal,
          "G1 R7 hysteresis transitions from Hard hold [6000..], drop to Soft at 5999, jump to Normal at 2999");
    Check(ClassifyPressureWithHysteresis(static_cast<PressureLevel>(99u), 3999u, validHyst) == PressureLevel::Normal &&
                  ClassifyPressureWithHysteresis(static_cast<PressureLevel>(99u), 4000u, validHyst) ==
                          PressureLevel::Soft &&
                  ClassifyPressureWithHysteresis(static_cast<PressureLevel>(99u), 8000u, validHyst) ==
                          PressureLevel::Hard,
          "G1 R7 invalid currentLevel falls back to enter-threshold classification without UB");

    // Stateful MemoryPressureHysteresis tracker: anti-chatter oscillation, GPU isolation & Reset().
    {
        MemoryPressureHysteresis tracker;
        Check(!tracker.IsConfigured() && tracker.CurrentLevel() == PressureLevel::Normal &&
                      tracker.TransitionCount() == 0u,
              "G1 R7 unconfigured MemoryPressureHysteresis defaults to Normal/0");
        Check(tracker.Update(UINT64_MAX) == PressureLevel::Normal && tracker.TransitionCount() == 0u,
              "G1 R7 unconfigured Update fails closed to Normal with 0 transitions");
        Check(tracker.Configure(badHystConfigs[4]) == ErrorCode::InvalidArgument && !tracker.IsConfigured(),
              "G1 R7 invalid Configure returns InvalidArgument and stays unconfigured");
        Check(tracker.Configure(validHyst) == ErrorCode::Ok && tracker.IsConfigured() &&
                      tracker.Config().softEnterBytes == 4000u && tracker.Config().hardExitBytes == 6000u,
              "G1 R7 valid Configure succeeds");
        Check(tracker.Configure(badHystConfigs[0]) == ErrorCode::InvalidArgument && tracker.IsConfigured() &&
                      tracker.Config().softEnterBytes == 4000u,
              "G1 R7 failed reconfigure preserves previous valid config");

        // Enter Soft and oscillate 100 times across [3000..4000]: 0 extra chatter transitions!
        Check(tracker.Update(4000u) == PressureLevel::Soft && tracker.TransitionCount() == 1u,
              "G1 R7 tracker enters Soft at softEnterBytes");
        for (uint64_t i = 0u; i < 100u; ++i) {
            const uint64_t occ = (i & 1u) ? 3000u : 4000u;
            Check(tracker.Update(occ) == PressureLevel::Soft, "G1 R7 Soft deadband suppresses chatter");
        }
        Check(tracker.TransitionCount() == 1u, "G1 R7 Soft oscillation produces 0 extra transitions");

        // Escalate to Hard and oscillate 100 times across [6000..8000]: 0 extra chatter transitions!
        Check(tracker.Update(8000u) == PressureLevel::Hard && tracker.TransitionCount() == 2u,
              "G1 R7 tracker enters Hard at hardEnterBytes");
        for (uint64_t i = 0u; i < 100u; ++i) {
            const uint64_t occ = (i & 1u) ? 6000u : 8000u;
            Check(tracker.Update(occ) == PressureLevel::Hard, "G1 R7 Hard deadband suppresses chatter");
        }
        Check(tracker.TransitionCount() == 2u, "G1 R7 Hard oscillation produces 0 extra transitions");

        // Step down Hard->Soft->Normal, then jump Normal->Hard->Normal.
        Check(tracker.Update(5999u) == PressureLevel::Soft && tracker.TransitionCount() == 3u,
              "G1 R7 Hard exits to Soft at hardExitBytes - 1");
        Check(tracker.Update(2999u) == PressureLevel::Normal && tracker.TransitionCount() == 4u,
              "G1 R7 Soft exits to Normal at softExitBytes - 1");
        Check(tracker.Update(8000u) == PressureLevel::Hard && tracker.TransitionCount() == 5u,
              "G1 R7 direct spike Normal->Hard increments transition count by 1");
        Check(tracker.Update(0u) == PressureLevel::Normal && tracker.TransitionCount() == 6u,
              "G1 R7 direct drop Hard->Normal increments transition count by 1");

        // Registry overload MUST track CPU live bytes ONLY and ignore RHI_GPU_Est!
        MemoryTagRegistry hystReg;
        Check(hystReg.RecordAlloc(MemoryTag::RHI_GPU_Est, 100000u) == ErrorCode::Ok,
              "G1 R7 alloc 100KB RHI_GPU_Est above hardEnterBytes");
        Check(tracker.Update(hystReg) == PressureLevel::Normal && tracker.TransitionCount() == 6u,
              "G1 R7 RHI_GPU_Est bytes never trigger CPU MemoryPressureHysteresis");
        Check(hystReg.RecordAlloc(MemoryTag::Asset, 4000u) == ErrorCode::Ok &&
                      tracker.Update(hystReg) == PressureLevel::Soft && tracker.TransitionCount() == 7u,
              "G1 R7 CPU Asset alloc triggers Soft in registry overload");
        Check(hystReg.RecordFree(MemoryTag::Asset, 1000u) == ErrorCode::Ok &&
                      tracker.Update(hystReg) == PressureLevel::Soft && tracker.TransitionCount() == 7u,
              "G1 R7 CPU drop to softExitBytes holds Soft");
        Check(hystReg.RecordFree(MemoryTag::Asset, 1u) == ErrorCode::Ok &&
                      tracker.Update(hystReg) == PressureLevel::Normal && tracker.TransitionCount() == 8u,
              "G1 R7 CPU drop below softExitBytes returns to Normal");

        tracker.Reset();
        Check(tracker.IsConfigured() && tracker.CurrentLevel() == PressureLevel::Normal &&
                      tracker.TransitionCount() == 0u,
              "G1 R7 Reset clears level & transitions while preserving configuration");
        h.MixU8(static_cast<uint8_t>(tracker.Update(5000u)));
        h.MixU64(tracker.TransitionCount());
    }

    // 1.5 DiagnosticsServer safe int64_t extremes, type guards, malformed values & capacity exhaustion.
    static DiagnosticsServer srv;
    srv.Reset();
    Check(srv.RegisterMetric(MetricDesc{0u, MetricKind::Counter, MetricUnit::Count, "zero_id", 4u}) ==
                  ErrorCode::InvalidArgument,
          "G1 DiagServer rejects id == 0");
    Check(srv.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "", 4u}) ==
                  ErrorCode::InvalidArgument,
          "G1 DiagServer rejects empty name");
    Check(srv.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "zero_card", 0u}) ==
                  ErrorCode::InvalidArgument,
          "G1 DiagServer rejects cardinality == 0");
    Check(srv.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "huge_card",
                                        DiagnosticsServer::kMaxAllowedLabelCardinality + 1u}) ==
                  ErrorCode::InvalidArgument,
          "G1 DiagServer rejects cardinality > 64");

    // Register 8 histograms (max) + verify 9th fails with OutOfCapacity, while non-histograms fill up to 32.
    for (uint32_t i = 1; i <= DiagnosticsServer::kMaxHistogramMetrics; ++i) {
        Check(srv.RegisterMetric(MetricDesc{i, MetricKind::Histogram, MetricUnit::Milliseconds, "hist", 4u}) ==
                      ErrorCode::Ok,
              "G1 DiagServer register histogram slot");
    }
    Check(srv.RegisterMetric(MetricDesc{99u, MetricKind::Histogram, MetricUnit::Milliseconds, "hist_overflow", 4u}) ==
                  ErrorCode::OutOfCapacity,
          "G1 DiagServer 9th histogram returns OutOfCapacity");
    Check(srv.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "dup_id", 4u}) ==
                  ErrorCode::AlreadyExists,
          "G1 DiagServer duplicate metric id rejected");

    // Register counter (id=100) and gauge (id=101), then fill remaining slots up to 32.
    Check(srv.RegisterMetric(MetricDesc{100u, MetricKind::Counter, MetricUnit::Count, "extreme_counter", 4u}) ==
                  ErrorCode::Ok,
          "G1 DiagServer register extreme counter");
    Check(srv.RegisterMetric(MetricDesc{101u, MetricKind::Gauge, MetricUnit::Percent, "strict_gauge", 4u}) ==
                  ErrorCode::Ok,
          "G1 DiagServer register strict gauge");
    for (uint32_t id = 200u; srv.RegisteredMetricCount() < DiagnosticsServer::kMaxMetrics; ++id) {
        Check(srv.RegisterMetric(MetricDesc{id, MetricKind::Counter, MetricUnit::Count, "filler", 4u}) == ErrorCode::Ok,
              "G1 DiagServer fill up to 32 metrics");
    }
    Check(srv.RegisterMetric(MetricDesc{999u, MetricKind::Counter, MetricUnit::Count, "slot33", 4u}) ==
                  ErrorCode::OutOfCapacity,
          "G1 DiagServer 33rd metric returns OutOfCapacity");

    // Type mismatch guards.
    Check(srv.Counter(101u, 1) == ErrorCode::InvalidState, "G1 DiagServer Counter on Gauge returns InvalidState");
    Check(srv.Counter(1u, 1) == ErrorCode::InvalidState, "G1 DiagServer Counter on Histogram returns InvalidState");
    Check(srv.Gauge(100u, 1.0) == ErrorCode::InvalidState, "G1 DiagServer Gauge on Counter returns InvalidState");
    Check(srv.Sample(100u, 1.0) == ErrorCode::InvalidState, "G1 DiagServer Sample on Counter returns InvalidState");
    Check(srv.Counter(8888u, 1) == ErrorCode::NotFound, "G1 DiagServer Counter on unknown id returns NotFound");
    Check(srv.MarkUnavailable(8888u, UnavailableReason::Dropped) == ErrorCode::NotFound,
          "G1 DiagServer MarkUnavailable on unknown id returns NotFound");

    // An overflow must not mutate either the exact counter or its availability metadata.
    {
        static DiagnosticsServer counters;
        counters.Reset();
        Check(counters.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "bounded", 1u}) ==
                      ErrorCode::Ok, "G1 register bounded counter");
        Check(counters.Counter(1, INT64_MAX) == ErrorCode::Ok, "G1 reach positive limit");
        Check(counters.Counter(1, 1) == ErrorCode::Overflow, "G1 INT64_MAX + 1 rejected");
        Check(counters.QueryMetric(1).sampleCount == 1 && counters.QueryMetric(1).value > 0,
              "G1 overflow preserves sample count and sign");
        Check(counters.Counter(1, INT64_MIN) == ErrorCode::Ok && counters.QueryMetric(1).value == -1,
              "G1 exact positive limit survived failed increment");
        Check(counters.Counter(1, -INT64_MAX) == ErrorCode::Ok, "G1 reach negative limit");
        Check(counters.MarkUnavailable(1, UnavailableReason::DeviceLost) == ErrorCode::Ok, "G1 mark unavailable");
        Check(counters.Counter(1, -1) == ErrorCode::Overflow, "G1 INT64_MIN - 1 rejected");
        const MetricValue failed = counters.QueryMetric(1);
        Check(!failed.IsAvailable() && failed.reason == UnavailableReason::DeviceLost && failed.sampleCount == 3,
              "G1 failed decrement preserves unavailable state");
        Check(counters.Counter(1, INT64_MAX) == ErrorCode::Ok && counters.QueryMetric(1).value == -1,
              "G1 exact negative limit survived failed decrement");
        Check(counters.Counter(1, INT64_MIN) == ErrorCode::Overflow, "G1 -1 + INT64_MIN rejected");
        Check(counters.Counter(1, 1) == ErrorCode::Ok && counters.QueryMetric(1).value == 0,
              "G1 counter accepts next valid increment");
    }

    // Safe int64_t extremes.
    Check(srv.Counter(100u, INT64_MAX - 7) == ErrorCode::Ok, "G1 DiagServer counter near INT64_MAX");
    Check(srv.Counter(100u, 7) == ErrorCode::Ok, "G1 DiagServer counter hits exact INT64_MAX");
    Check(srv.Counter(100u, -INT64_MAX) == ErrorCode::Ok, "G1 DiagServer counter back to 0");
    Check(srv.Counter(100u, -INT64_MAX) == ErrorCode::Ok, "G1 DiagServer counter down to -INT64_MAX");
    Check(srv.Counter(100u, -1) == ErrorCode::Ok, "G1 DiagServer counter hits exact INT64_MIN");
    Check(srv.Counter(100u, INT64_MAX) == ErrorCode::Ok, "G1 DiagServer counter back to -1");
    Check(srv.Counter(100u, 43) == ErrorCode::Ok, "G1 DiagServer counter settles at +42");
    const MetricValue ctrVal = srv.QueryMetric(100u);
    Check(ctrVal.IsAvailable() && ctrVal.value == 42.0 && ctrVal.sampleCount == 7u,
          "G1 DiagServer counter exact after INT64_MAX/INT64_MIN excursions");

    // Malformed Gauge & Sample values do not overwrite prior valid state.
    Check(srv.Gauge(101u, 75.5) == ErrorCode::Ok, "G1 DiagServer valid gauge 75.5");
    Check(srv.Gauge(101u, static_cast<double>(NAN)) == ErrorCode::InvalidArgument, "G1 DiagServer rejects NaN gauge");
    Check(srv.Gauge(101u, static_cast<double>(INFINITY)) == ErrorCode::InvalidArgument,
          "G1 DiagServer rejects +Inf gauge");
    Check(srv.Gauge(101u, -static_cast<double>(INFINITY)) == ErrorCode::InvalidArgument,
          "G1 DiagServer rejects -Inf gauge");
    Check(srv.QueryMetric(101u).IsAvailable() && srv.QueryMetric(101u).value == 75.5,
          "G1 DiagServer gauge preserves prior valid value after bad inputs");

    Check(srv.Sample(1u, 3.25) == ErrorCode::Ok, "G1 DiagServer valid histogram sample");
    Check(srv.Sample(1u, -0.5) == ErrorCode::InvalidArgument, "G1 DiagServer rejects negative histogram sample");
    Check(srv.Sample(1u, static_cast<double>(NAN)) == ErrorCode::InvalidArgument, "G1 DiagServer rejects NaN sample");
    Check(srv.MarkUnavailable(1u, UnavailableReason::None) == ErrorCode::Ok,
          "G1 DiagServer MarkUnavailable(None) succeeds");
    const MetricValue coercedUnavail = srv.QueryMetric(1u);
    Check(!coercedUnavail.IsAvailable() && coercedUnavail.reason == UnavailableReason::UnsupportedBackend,
          "G1 DiagServer MarkUnavailable(None) coerces to UnsupportedBackend");
    Check(!srv.QueryHistogramPercentile(1u, 95.0).IsAvailable(),
          "G1 DiagServer QueryHistogramPercentile respects forceUnavailable");
    Check(srv.Sample(1u, 4.0) == ErrorCode::Ok && srv.QueryMetric(1u).IsAvailable(),
          "G1 DiagServer subsequent valid Sample clears forceUnavailable");
    h.MixMetricValue(ctrVal);
    h.MixMetricValue(srv.QueryMetric(101u));
    h.MixMetricValue(srv.QueryMetric(1u));

    // 1.6 GpuTimestampCorrelator multi-width wraparound, malformed readback & 64-slot saturation.
    static GpuTimestampCorrelator gpu;
    gpu.Reset();
    Check(gpu.SubmitPass(1u, 1u, "", 0u) == ErrorCode::InvalidArgument, "G1 GPU rejects empty passName");
    Check(gpu.SubmitPass(1u, 1u, "BadQ", GpuTimestampCorrelator::kMaxQueues) == ErrorCode::InvalidArgument,
          "G1 GPU rejects out-of-range queueIndex");
    Check(gpu.QueueHistogram(GpuTimestampCorrelator::kMaxQueues) == nullptr,
          "G1 GPU out-of-range QueueHistogram returns nullptr");

    // 48-bit wraparound: (0x0005 - 0x0000FFFFFFFFFFFF) & 0x0000FFFFFFFFFFFF = 6 ticks * 100000 ns = 0.6 ms.
    Check(gpu.SubmitPass(10u, 10u, "Wrap48", 0u) == ErrorCode::Ok, "G1 GPU submit Wrap48");
    GpuReadbackResult rb48{};
    rb48.queryId = 10u;
    rb48.readbackFrameId = 13u;
    rb48.startTicks = UINT64_C(0x0000FFFFFFFFFFFF);
    rb48.endTicks = 5u;
    rb48.tickWrapMask = UINT64_C(0x0000FFFFFFFFFFFF);
    rb48.timestampPeriodNs = 100000.0;
    GpuPassSample out48{};
    Check(gpu.CompleteReadback(rb48, out48) == ErrorCode::Ok, "G1 GPU complete Wrap48");
    Check(out48.durationMs.IsAvailable() && fabs(out48.durationMs.value - 0.6) < 1e-6 &&
                  out48.readbackLatencyFrames == 3u,
          "G1 GPU 48-bit wraparound exact 0.6ms, latency 3");

    // 64-bit wraparound + readbackFrameId < submissionFrameId (clamped to 0, no underflow).
    Check(gpu.SubmitPass(20u, 20u, "Wrap64", 1u) == ErrorCode::Ok, "G1 GPU submit Wrap64");
    GpuReadbackResult rb64{};
    rb64.queryId = 20u;
    rb64.readbackFrameId = 15u; // Earlier than submissionFrameId=20
    rb64.startTicks = UINT64_MAX - 99u;
    rb64.endTicks = 100u; // delta = 200 ticks * 1000 ns = 0.2 ms
    rb64.tickWrapMask = UINT64_MAX;
    rb64.timestampPeriodNs = 1000.0;
    GpuPassSample out64{};
    Check(gpu.CompleteReadback(rb64, out64) == ErrorCode::Ok, "G1 GPU complete Wrap64");
    Check(out64.durationMs.IsAvailable() && fabs(out64.durationMs.value - 0.2) < 1e-6 &&
                  out64.readbackLatencyFrames == 0u,
          "G1 GPU 64-bit wraparound exact 0.2ms, backwards frame latency clamped to 0");

    // Malformed readbacks: period=0, period=-1, period=NaN, mask=0, overflow to Inf.
    struct BadGpuCase {
        uint32_t qid;
        double periodNs;
        uint64_t mask;
        uint64_t start;
        uint64_t end;
        UnavailableReason expected;
    };
    const BadGpuCase badGpuCases[] = {
            {30u, 0.0, UINT64_MAX, 0u, 100u, UnavailableReason::UnsupportedBackend},
            {31u, -5.0, UINT64_MAX, 0u, 100u, UnavailableReason::UnsupportedBackend},
            {32u, static_cast<double>(NAN), UINT64_MAX, 0u, 100u, UnavailableReason::UnsupportedBackend},
            {33u, 1.0, 0u, 0u, 100u, UnavailableReason::UnsupportedBackend},
            {34u, DBL_MAX, UINT64_MAX, 0u, 1000000000u, UnavailableReason::GpuDisjoint},
    };
    for (const BadGpuCase& bc : badGpuCases) {
        Check(gpu.SubmitPass(30u, bc.qid, "BadCase", 2u) == ErrorCode::Ok, "G1 GPU submit malformed case");
        GpuReadbackResult rb{};
        rb.queryId = bc.qid;
        rb.readbackFrameId = 31u;
        rb.startTicks = bc.start;
        rb.endTicks = bc.end;
        rb.timestampPeriodNs = bc.periodNs;
        rb.tickWrapMask = bc.mask;
        rb.timestampSupported = true;
        GpuPassSample s{};
        Check(gpu.CompleteReadback(rb, s) == ErrorCode::Ok, "G1 GPU malformed readback completes");
        Check(!s.durationMs.IsAvailable() && s.durationMs.reason == bc.expected,
              "G1 GPU malformed readback reports explicit Unavailable (never Available 0)");
        h.MixMetricValue(s.durationMs);
    }

    // Pending capacity exhaustion (64) + 65th drop + OnDeviceLost drains all 64.
    for (uint32_t q = 0; q < GpuTimestampCorrelator::kMaxPendingQueries; ++q) {
        Check(gpu.SubmitPass(50u + q, 1000u + q, "Pend", q % GpuTimestampCorrelator::kMaxQueues) == ErrorCode::Ok,
              "G1 GPU fill pending query slot");
    }
    Check(gpu.SubmitPass(200u, 9999u, "Overflow", 0u) == ErrorCode::OutOfCapacity &&
                  gpu.DroppedSubmissionCount() == 1u,
          "G1 GPU 65th pending submit returns OutOfCapacity & increments DroppedSubmissionCount");
    GpuPassSample missingSample{};
    GpuReadbackResult missingRb{};
    missingRb.queryId = 9999u;
    Check(gpu.CompleteReadback(missingRb, missingSample) == ErrorCode::NotFound,
          "G1 GPU CompleteReadback unknown query returns NotFound");
    gpu.OnDeviceLost(500u);
    Check(gpu.PendingCount() == 0u, "G1 GPU OnDeviceLost drains all 64 pending queries");
    h.MixU64(gpu.DroppedSubmissionCount());
    h.MixU64(gpu.UnavailableSampleCount());

    // 1.7 TelemetryRingBuffer capacity-1 & 500-cycle wraparound stress.
    TelemetryRingBuffer<uint32_t, 1> cap1Drop(RingOverflowPolicy::DropNewest);
    uint32_t popped = 0;
    Check(!cap1Drop.Pop(popped), "G1 Ring cap1 empty Pop returns false");
    Check(cap1Drop.PeekAt(0) == nullptr, "G1 Ring cap1 empty PeekAt(0) == nullptr");
    Check(cap1Drop.Push(11u) && !cap1Drop.Push(22u), "G1 Ring cap1 DropNewest rejects 2nd push");
    Check(cap1Drop.Size() == 1u && cap1Drop.DroppedCount() == 1u && *cap1Drop.PeekAt(0) == 11u,
          "G1 Ring cap1 DropNewest retains 11");
    Check(cap1Drop.PeekAt(1) == nullptr, "G1 Ring cap1 PeekAt(1) == nullptr");
    Check(cap1Drop.Pop(popped) && popped == 11u && cap1Drop.IsEmpty(), "G1 Ring cap1 Pop drains");

    TelemetryRingBuffer<uint32_t, 5> ring(RingOverflowPolicy::OverwriteOldest);
    for (uint32_t i = 0; i < 500u; ++i) {
        Check(ring.Push(i), "G1 Ring OverwriteOldest push always succeeds");
        if ((i % 7u) == 0u) {
            Check(ring.Pop(popped), "G1 Ring interleaved Pop succeeds");
            h.MixU32(popped);
        }
    }
    Check(ring.Size() <= ring.MaxCapacity(), "G1 Ring size never exceeds capacity");
    Check(ring.TotalPushed() == 500u, "G1 Ring TotalPushed == 500");
    h.MixU64(ring.TotalPushed());
    h.MixU64(ring.OverwrittenCount());

    return h.Finish();
}

// ============================================================================
// Group 2: Scope Imbalance & Profiler Guard
// ============================================================================
uint64_t TestG2ScopeImbalanceGuards() {
    CanonicalHasher h;
    static CpuProfiler cpu;
    cpu.Reset();

    // 2.1 Default / inactive / forged / out-of-bounds tokens.
    CpuScopeToken emptyTok{};
    Check(cpu.EndScope(emptyTok, 1u, 1000u) == ErrorCode::InvalidHandle,
          "G2 inactive default CpuScopeToken rejected with InvalidHandle");

    CpuScopeToken forgedOob{};
    forgedOob.active = true;
    forgedOob.scopeSlot = 0u; // m_scopeCount is currently 0
    forgedOob.threadId = 1u;
    forgedOob.startNs = 100u;
    Check(cpu.EndScope(forgedOob, 1u, 200u) == ErrorCode::InvalidHandle,
          "G2 forged scopeSlot == m_scopeCount rejected with InvalidHandle");

    forgedOob.scopeSlot = 0xFFFFFFFFu;
    Check(cpu.EndScope(forgedOob, 1u, 200u) == ErrorCode::InvalidHandle,
          "G2 forged scopeSlot == 0xFFFFFFFF rejected with InvalidHandle");
    Check(cpu.CrossThreadRejectCount() == 0u && cpu.EventRing().Size() == 0u,
          "G2 invalid handles leave crossThreadRejects and event ring untouched");

    // 2.2 Empty name & disabled profiler guards.
    Check(!cpu.BeginScope("", 1u, 1u, 1000u).active, "G2 empty scope name returns inactive token");
    cpu.SetEnabled(false);
    Check(!cpu.BeginScope("DisabledScope", 1u, 1u, 1000u).active, "G2 disabled profiler returns inactive token");
    cpu.RecordFrameIntervalMs(77u, 16.67);
    Check(cpu.LastFrameId() == 77u && cpu.FrameIntervalHistogram().Count() == 0u,
          "G2 disabled profiler updates LastFrameId without recording histogram");
    {
        DeterministicClock clk{1000u, 500u, 0u};
        NOVA_PROFILE_SCOPE(cpu, "DisabledMacro", 77u, 1u, &StepDeterministicClock, &clk);
        Check(clk.calls == 0u, "G2 disabled profiler ScopedCpuZone never invokes clockFn");
    }
    cpu.SetEnabled(true);

    // 2.3 Cross-thread EndScope & backwards clock rejection.
    const CpuScopeToken tMain = cpu.BeginScope("RenderFrame", 10u, 100u, 5000000u, 9001u);
    Check(tMain.active, "G2 BeginScope RenderFrame active");
    Check(cpu.EndScope(tMain, 101u, 6000000u) == ErrorCode::CrossContext,
          "G2 EndScope on wrong thread 101 rejected with CrossContext");
    Check(cpu.EndScope(tMain, 0u, 6000000u) == ErrorCode::CrossContext,
          "G2 EndScope on wrong thread 0 rejected with CrossContext");
    Check(cpu.CrossThreadRejectCount() == 2u, "G2 CrossThreadRejectCount == 2");
    Check(cpu.EndScope(tMain, 100u, 4999999u) == ErrorCode::InvalidArgument,
          "G2 EndScope with endNs < startNs rejected with InvalidArgument");
    const Histogram* renderHist = cpu.FindScopeHistogram("RenderFrame");
    Check(renderHist != nullptr && renderHist->Count() == 0u && cpu.EventRing().Size() == 0u,
          "G2 rejected cross-thread & backwards-clock EndScopes pollute zero samples");

    // Zero-duration & max uint64 duration boundaries.
    Check(cpu.EndScope(tMain, 100u, 5000000u) == ErrorCode::Ok, "G2 zero-duration scope succeeds");
    Check(renderHist->Count() == 1u && renderHist->Min().value == 0.0, "G2 zero-duration recorded as 0.0ms");

    const CpuScopeToken tMax = cpu.BeginScope("MaxDur", 10u, 100u, 0u, 9002u);
    Check(tMax.active && cpu.EndScope(tMax, 100u, UINT64_MAX) == ErrorCode::Ok,
          "G2 UINT64_MAX duration scope succeeds without UB");
    const Histogram* maxHist = cpu.FindScopeHistogram("MaxDur");
    Check(maxHist != nullptr && maxHist->BucketCountAt(Histogram::kBucketCount - 1u) == 1u,
          "G2 UINT64_MAX duration lands in overflow bucket");

    // 2.4 Stale token invalidated by Reset().
    const CpuScopeToken staleBeforeReset = cpu.BeginScope("Stale", 11u, 100u, 1000u);
    Check(staleBeforeReset.active, "G2 scope begun before Reset");
    cpu.Reset();
    Check(cpu.EndScope(staleBeforeReset, 100u, 2000u) == ErrorCode::InvalidHandle,
          "G2 stale token after Reset rejected with InvalidHandle");

    // Rejected labels must never reserve slots, even if they share a valid 31-byte prefix.
    const char longName[] = "01234567890123456789012345678901";
    const char embeddedNull[] = {'a', '\0', 'b'};
    for (size_t i = 0; i < CpuProfiler::kMaxNamedScopes + 1; ++i) {
        Check(!cpu.BeginScope(longName, 1, 1, 0).active, "G2 reject 32-byte scope name");
    }
    Check(!cpu.BeginScope(StringView(embeddedNull, sizeof(embeddedNull)), 1, 1, 0).active,
          "G2 reject embedded NUL");
    Check(cpu.ScopeCount() == 0, "G2 invalid names consume no slots");
    cpu.Reset();
    const CpuScopeToken old = cpu.BeginScope("Same", 1, 1, 0);
    cpu.Reset();
    const CpuScopeToken live = cpu.BeginScope("Same", 1, 1, 0);
    const CpuScopeToken copy = live;
    const CpuScopeToken nested = cpu.BeginScope("Same", 1, 1, 0);
    static CpuProfiler other;
    other.Reset();
    const CpuScopeToken foreign = other.BeginScope("Same", 1, 1, 0);
    Check(cpu.EndScope(old, 1, 1) == ErrorCode::InvalidHandle, "G2 reject stale token after identical slot reuse");
    Check(cpu.EndScope(foreign, 1, 1) == ErrorCode::InvalidHandle, "G2 reject token from another profiler");
    Check(other.EndScope(foreign, 1, 1) == ErrorCode::Ok, "G2 owner can close after foreign rejection");
    Check(cpu.EndScope(live, 1, 1) == ErrorCode::Ok, "G2 first valid close succeeds");
    Check(cpu.EndScope(live, 1, 1) == ErrorCode::InvalidHandle, "G2 reject replay");
    const CpuScopeToken replacement = cpu.BeginScope("Same", 1, 1, 0);
    Check(cpu.EndScope(copy, 1, 1) == ErrorCode::InvalidHandle, "G2 reject copied token after reuse");
    Check(cpu.EndScope(nested, 1, 1) == ErrorCode::Ok && cpu.EndScope(replacement, 1, 1) == ErrorCode::Ok,
          "G2 identical active tokens close independently");
    const Histogram* same = cpu.FindScopeHistogram("Same");
    Check(same != nullptr && same->Count() == 3 && cpu.EventRing().Size() == 3,
          "G2 replays do not publish additional samples");
    cpu.Reset();
    CpuScopeToken pending[64]{};
    bool allActive = true;
    for (CpuScopeToken& token : pending) {
        token = cpu.BeginScope("Full", 1, 1, 1);
        allActive = allActive && token.active;
    }
    Check(allActive && !cpu.BeginScope("Extra", 1, 1, 1).active && cpu.ScopeCount() == 1,
          "G2 pending limit leaves names untouched");
    Check(cpu.EndScope(pending[10], 1, 2) == ErrorCode::Ok, "G2 free pending slot");
    const CpuScopeToken refill = cpu.BeginScope("Extra", 1, 1, 1);
    Check(refill.active && cpu.EndScope(refill, 1, 2) == ErrorCode::Ok, "G2 reuse capacity after close");
    cpu.Reset();

    // 2.5 Unclosed/abandoned scopes + out-of-order interleaved correlationId scopes.
    for (uint32_t i = 0; i < 50u; ++i) {
        const CpuScopeToken abandoned = cpu.BeginScope("Abandoned", 20u + i, 1u, 1000u * i, 500u + i);
        Check(abandoned.active, "G2 abandoned BeginScope succeeds");
        // Intentionally never call EndScope on abandoned tokens!
    }
    const CpuScopeToken interA = cpu.BeginScope("AsyncTaskA", 30u, 1u, 1000000u, 1001u);
    const CpuScopeToken interB = cpu.BeginScope("AsyncTaskB", 30u, 1u, 1200000u, 1002u);
    Check(cpu.EndScope(interA, 1u, 1500000u) == ErrorCode::Ok, "G2 interleaved EndScope A succeeds");
    Check(cpu.EndScope(interB, 1u, 2200000u) == ErrorCode::Ok, "G2 interleaved EndScope B succeeds");
    Check(cpu.FindScopeHistogram("Abandoned")->Count() == 0u, "G2 abandoned scopes record 0 completed samples");
    Check(fabs(cpu.FindScopeHistogram("AsyncTaskA")->Max().value - 0.5) < 1e-4,
          "G2 interleaved AsyncTaskA duration == 0.5ms");
    Check(fabs(cpu.FindScopeHistogram("AsyncTaskB")->Max().value - 1.0) < 1e-4,
          "G2 interleaved AsyncTaskB duration == 1.0ms");

    // 2.6 Exact 31-char label boundary & kMaxNamedScopes == 16 saturation.
    cpu.Reset();
    const char* exact31 = "scope_name_with_exact_31_chars!";
    Check(strlen(exact31) == 31u, "G2 exact31 length == 31");
    const CpuScopeToken t31a = cpu.BeginScope(exact31, 1u, 1u, 1000000u);
    const CpuScopeToken t31b = cpu.BeginScope(exact31, 1u, 1u, 2000000u);
    Check(t31a.active && t31b.active && t31a.scopeSlot == t31b.scopeSlot,
          "G2 31-char scope name deduplicates to single slot");
    Check(cpu.EndScope(t31a, 1u, 1500000u) == ErrorCode::Ok && cpu.EndScope(t31b, 1u, 2500000u) == ErrorCode::Ok,
          "G2 31-char scopes complete cleanly");
    Check(cpu.FindScopeHistogram(exact31) != nullptr && cpu.FindScopeHistogram(exact31)->Count() == 2u,
          "G2 FindScopeHistogram matches 31-char name");

    for (size_t i = 1; i < CpuProfiler::kMaxNamedScopes; ++i) {
        char nameBuf[24]{};
        snprintf(nameBuf, sizeof(nameBuf), "slot_%02u", static_cast<unsigned>(i));
        const CpuScopeToken tok = cpu.BeginScope(nameBuf, 2u, 1u, 1000000u * i);
        Check(tok.active && cpu.EndScope(tok, 1u, 1000000u * i + 250000u) == ErrorCode::Ok,
              "G2 fill named scope slot up to 16");
    }
    Check(cpu.ScopeCount() == CpuProfiler::kMaxNamedScopes, "G2 ScopeCount == 16");
    const CpuScopeToken overflowScope = cpu.BeginScope("slot_17_overflow", 3u, 1u, 1000u);
    Check(!overflowScope.active && cpu.EndScope(overflowScope, 1u, 2000u) == ErrorCode::InvalidHandle,
          "G2 17th unique scope returns inactive token & EndScope returns InvalidHandle");
    Check(cpu.ScopeCount() == CpuProfiler::kMaxNamedScopes, "G2 ScopeCount stays capped at 16");

    // 2.7 ScopedCpuZone RAII null guards, 8-level nesting, and Shipping compile-out.
    DeterministicClock nestedClk{1000000u, 100000u, 0u};
    {
        NOVA_PROFILE_SCOPE(cpu, "slot_01", 40u, 7u, &StepDeterministicClock, &nestedClk);
        {
            NOVA_PROFILE_SCOPE(cpu, "slot_02", 40u, 7u, &StepDeterministicClock, &nestedClk);
            {
                NOVA_PROFILE_SCOPE(cpu, "slot_01", 40u, 7u, &StepDeterministicClock, &nestedClk); // recursive same name
            }
        }
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    // Null profiler & null clockFn RAII guards.
    {
        ScopedCpuZone nullProf(nullptr, "slot_01", 41u, 7u, &StepDeterministicClock, &nestedClk);
        ScopedCpuZone nullClk(&cpu, "slot_01", 41u, 7u, nullptr, nullptr);
    }
    Check(nestedClk.calls == 6u, "G2 Development/Debug nested ScopedCpuZone invokes clock 6 times (3 pairs)");
    Check(cpu.FindScopeHistogram("slot_01")->Count() == 3u, "G2 recursive nested scope records both outer & inner");
    Check(cpu.FindScopeHistogram("slot_02")->Count() == 2u, "G2 inner scope records sample");
#else
    Check(nestedClk.calls == 0u, "G2 Shipping compiles out NOVA_PROFILE_SCOPE with 0 clock calls");
    uint64_t frameSideEffect = 0;
    NOVA_PROFILE_FRAME(cpu, ++frameSideEffect, 16.0);
    Check(frameSideEffect == 0u, "G2 Shipping compiles out NOVA_PROFILE_FRAME with 0 argument evaluation");
#endif

    // 2.8 Event ring overflow under DropNewest & OverwriteOldest while Histogram keeps all 100 samples.
    for (int policyIdx = 0; policyIdx < 2; ++policyIdx) {
        cpu.Reset();
        const RingOverflowPolicy policy =
                (policyIdx == 0) ? RingOverflowPolicy::DropNewest : RingOverflowPolicy::OverwriteOldest;
        cpu.SetOverflowPolicy(policy);
        for (uint64_t i = 0; i < 100u; ++i) {
            const CpuScopeToken tok = cpu.BeginScope("HotLoop", i, 1u, i * 1000000u, i + 1000u);
            Check(tok.active && cpu.EndScope(tok, 1u, i * 1000000u + (i + 1u) * 10000u) == ErrorCode::Ok,
                  "G2 HotLoop scope begin/end");
        }
        const Histogram* hotHist = cpu.FindScopeHistogram("HotLoop");
        Check(hotHist != nullptr && hotHist->Count() == 100u,
              "G2 Histogram retains all 100 samples despite 64-slot ring overflow");
        Check(cpu.EventRing().Size() == CpuProfiler::kEventRingCapacity, "G2 EventRing capped at 64");
        if (policy == RingOverflowPolicy::DropNewest) {
            Check(cpu.EventRing().DroppedCount() == 36u && cpu.EventRing().PeekAt(0)->frameId == 0u &&
                          cpu.EventRing().PeekAt(63)->frameId == 63u,
                  "G2 DropNewest retains frames 0..63 and counts 36 drops");
        } else {
            Check(cpu.EventRing().OverwrittenCount() == 36u && cpu.EventRing().PeekAt(0)->frameId == 36u &&
                          cpu.EventRing().PeekAt(63)->frameId == 99u,
                  "G2 OverwriteOldest retains frames 36..99 and counts 36 overwrites");
        }
        h.MixHistogram(*hotHist);
        h.MixU64(cpu.EventRing().TotalPushed());
        h.MixU64(cpu.EventRing().DroppedCount());
        h.MixU64(cpu.EventRing().OverwrittenCount());
        for (size_t k = 0; k < cpu.EventRing().Size(); ++k) {
            const CpuScopeSample* s = cpu.EventRing().PeekAt(k);
            h.MixU64(s->frameId);
            h.MixU64(s->correlationId);
            h.MixF64(s->durationMs);
        }
    }

    return h.Finish();
}

// ============================================================================
// Group 3: Zero-Alloc Hot Path & Allocator Fault Injection
// ============================================================================
struct HotPathAudit {
    uint64_t hash = 0;
    uint64_t hotAllocs = 0;
    uint64_t hotFrees = 0;
};

HotPathAudit TestG3ZeroAllocHotPath(FaultInjectingAllocator& allocator, MemoryTagRegistry& memRegistry) {
    HotPathAudit audit{};
    CanonicalHasher h;

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    // 3.1 Invalid allocator, zero-budget init, and overflow-budget rejection.
    {
        DebugDrawCollector collector;
        DebugDrawBudget tiny{};
        tiny.maxLines2D = 8u;
        tiny.maxRects2D = 4u;
        tiny.maxCircles2D = 4u;
        tiny.maxMarkers2D = 4u;

        Check(collector.Initialize(AllocatorContext{}, tiny, &memRegistry) == ErrorCode::InvalidArgument,
              "G3 DebugDraw rejects invalid AllocatorContext");

        DebugDrawBudget overflowBudget{};
        overflowBudget.maxLines2D = UINT32_MAX;
        Check(collector.Initialize(allocator.Context(), overflowBudget, &memRegistry) == ErrorCode::OutOfMemory,
              "G3 DebugDraw rejects overflowing maxLines2D safely");
        Check(!collector.IsInitialized() && allocator.ActiveCount() == 0u && allocator.ActiveBytes() == 0u,
              "G3 DebugDraw overflow init leaves 0 leaks");

        DebugDrawBudget zeroBudget{};
        zeroBudget.maxLines2D = 0u;
        zeroBudget.maxRects2D = 0u;
        zeroBudget.maxCircles2D = 0u;
        zeroBudget.maxMarkers2D = 0u;
        const uint64_t allocsBeforeZero = allocator.TotalAllocationCount();
        Check(collector.Initialize(allocator.Context(), zeroBudget, &memRegistry) == ErrorCode::Ok,
              "G3 DebugDraw zero-budget init succeeds");
        Check(allocator.TotalAllocationCount() == allocsBeforeZero && collector.AllocatedBytes() == 0u,
              "G3 DebugDraw zero-budget performs 0 allocations");
        collector.BeginFrame(1u, 0.016f);
        Check(!collector.Draw2D().Line(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f), ColorRGBA8(255, 0, 0)),
              "G3 DebugDraw zero-budget safely drops push");
        Check(collector.Stats().frameDroppedPrimitives == 1u && collector.Stats().budgetExceeded,
              "G3 DebugDraw zero-budget counts drop");
        collector.EndFrame();
        collector.Shutdown();
        collector.Shutdown(); // Idempotent double shutdown
        Check(allocator.ActiveCount() == 0u && allocator.InvalidDeallocationCount() == 0u,
              "G3 DebugDraw idempotent Shutdown zero leaks");

        // 3.2 Partial-init fault injection across all 4 internal buffer allocations -> 0 leaks on every failure!
        for (uint64_t failStep = 1u; failStep <= 4u; ++failStep) {
            allocator.ArmFailAt(failStep);
            const ErrorCode ec = collector.Initialize(allocator.Context(), tiny, &memRegistry);
            allocator.ClearFault();
            Check(ec == ErrorCode::OutOfMemory, "G3 DebugDraw partial OOM returns OutOfMemory");
            Check(!collector.IsInitialized(), "G3 DebugDraw partial OOM leaves uninitialized");
            Check(allocator.ActiveCount() == 0u && allocator.ActiveBytes() == 0u,
                  "G3 DebugDraw partial OOM cleans up all prior buffers with 0 leaks");
            Check(memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes == 0u,
                  "G3 DebugDraw partial OOM leaves Diagnostics tag liveBytes == 0");
        }
        Check(allocator.InjectedFailures() == 4u, "G3 all 4 fault-injection points exercised");

        // 3.3 Re-initialization without explicit Shutdown cleanly releases previous buffers.
        Check(collector.Initialize(allocator.Context(), tiny, &memRegistry) == ErrorCode::Ok,
              "G3 DebugDraw first init succeeds");
        const uint64_t firstBytes = collector.AllocatedBytes();
        DebugDrawBudget larger{};
        larger.maxLines2D = 128u;
        larger.maxRects2D = 32u;
        larger.maxCircles2D = 32u;
        larger.maxMarkers2D = 32u;
        Check(collector.Initialize(allocator.Context(), larger, &memRegistry) == ErrorCode::Ok,
              "G3 DebugDraw re-init without Shutdown succeeds");
        Check(collector.AllocatedBytes() > firstBytes &&
                      memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes == collector.AllocatedBytes(),
              "G3 DebugDraw re-init replaces memory tracking cleanly");

        // 3.4 Malformed DebugDraw geometry & null collector guards.
        DebugDraw2D null2D(nullptr);
        Check(!null2D.Line(Vec2(), Vec2(), ColorRGBA8()), "G3 null DebugDraw2D Line safe");
        collector.BeginFrame(1u, 0.016f);
        Check(!collector.Draw2D().Circle(Vec2(), -1.0f, ColorRGBA8()), "G3 Circle rejects negative radius");
        Check(!collector.Draw2D().Circle(Vec2(), static_cast<float>(NAN), ColorRGBA8()), "G3 Circle rejects NaN radius");
        Check(!collector.Draw2D().WireframeMarker(Vec2(), -0.5f, ColorRGBA8()), "G3 Marker rejects negative extent");
        Check(!collector.Draw2D().WireframeMarker(Vec2(), static_cast<float>(NAN), ColorRGBA8()),
              "G3 Marker rejects NaN extent");
        Check(!collector.Draw2D().Grid(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), 0.0f, ColorRGBA8()),
              "G3 Grid rejects cellSize == 0");
        Check(!collector.Draw2D().Grid(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), -1.0f, ColorRGBA8()),
              "G3 Grid rejects negative cellSize");
        Check(!collector.Draw2D().Grid(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), static_cast<float>(NAN),
                                       ColorRGBA8()),
              "G3 Grid rejects NaN cellSize");
        const Vec2 singlePt[1] = {Vec2(1.0f, 2.0f)};
        Check(!collector.Draw2D().Polyline(Span<const Vec2>(singlePt, 1), ColorRGBA8()),
              "G3 Polyline rejects < 2 points");
        // Segments clamping: 0 -> 3.
        Check(collector.Draw2D().Circle(Vec2(1.0f, 2.0f), 5.0f, ColorRGBA8(), 0u), "G3 Circle clamps segments 0->3");
        Check(collector.Circles2D().Size() == 1u && collector.Circles2D()[0].segments == 3u,
              "G3 Circle segments clamped to 3");
        collector.EndFrame();

        // 3.5 HOT-PATH ZERO-ALLOC PROOF across all diagnostics subsystems!
        static CpuProfiler hotCpu;
        static DiagnosticsServer hotSrv;
        static GpuTimestampCorrelator hotGpu;
        static StructuredLogger hotLog;
        static FailureCaptureBuffer hotCap;
        MemoryTagRegistry hotMem;
        MemoryPressureController hotCtrl;
        MemoryPressureHysteresis hotHyst;

        hotCpu.Reset();
        hotSrv.Reset();
        hotGpu.Reset();
        hotLog.Reset();
        hotCap.Reset();
        (void)hotSrv.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "hot_ctr", 4u});
        (void)hotSrv.RegisterMetric(MetricDesc{2u, MetricKind::Gauge, MetricUnit::Milliseconds, "hot_gauge", 4u});
        (void)hotSrv.RegisterMetric(MetricDesc{3u, MetricKind::Histogram, MetricUnit::Milliseconds, "hot_hist", 4u});
        (void)hotCtrl.Configure(MemoryBudgetConfig{1024u, 4096u});
        (void)hotHyst.Configure(MemoryPressureHysteresisConfig{1024u, 768u, 4096u, 3072u});

        const uint64_t allocsBefore = allocator.TotalAllocationCount();
        const uint64_t freesBefore = allocator.TotalDeallocationCount();

        const Vec2 tri[3] = {Vec2(0.0f, 0.0f), Vec2(4.0f, 0.0f), Vec2(2.0f, 3.0f)};
        for (uint64_t frame = 1u; frame <= 20u; ++frame) {
            collector.BeginFrame(frame, 0.016f);
            for (uint32_t k = 0; k < 140u; ++k) {
                (void)collector.Draw2D().Line(Vec2(static_cast<float>(k), 0.0f), Vec2(static_cast<float>(k), 2.0f),
                                              ColorRGBA8(255, 128, 0), DebugDrawSpace::World, (k & 1u) + 1u, 0u,
                                              (k == 0u) ? 0.05f : 0.0f);
            }
            (void)collector.Draw2D().Polyline(Span<const Vec2>(tri, 3), ColorRGBA8(255, 255, 255), true,
                                              DebugDrawSpace::World, 1u);
            (void)collector.Draw2D().Grid(Rect2(Vec2(0.0f, 0.0f), Vec2(8.0f, 8.0f)), 2.0f, ColorRGBA8(64, 64, 64),
                                          DebugDrawSpace::World, 2u);
            if ((frame % 5u) == 0u) {
                collector.ClearWorld(2u);
            }
            collector.EndFrame();

            for (uint64_t s = 0; s < 25u; ++s) {
                const uint64_t t0 = (frame * 100u + s) * 100000u;
                const CpuScopeToken tok = hotCpu.BeginScope("Tick", frame, 1u, t0, s);
                (void)hotCpu.EndScope(tok, 1u, t0 + 150000u);
                (void)hotSrv.Counter(1u, 1);
                (void)hotSrv.Gauge(2u, static_cast<double>(s) * 0.25);
                (void)hotSrv.Sample(3u, 0.5 + static_cast<double>(s) * 0.1);
            }
            hotCpu.RecordFrameIntervalMs(frame, 16.0);

            (void)hotGpu.SubmitPass(frame, static_cast<uint32_t>(frame), "Main", 0u);
            GpuReadbackResult rb{};
            rb.queryId = static_cast<uint32_t>(frame);
            rb.readbackFrameId = frame + 2u;
            rb.startTicks = frame * 1000u;
            rb.endTicks = frame * 1000u + 500u;
            rb.timestampPeriodNs = 1000.0;
            GpuPassSample gpuOut{};
            (void)hotGpu.CompleteReadback(rb, gpuOut);

            (void)hotMem.RecordAlloc(MemoryTag::TempFrame, 256u);
            h.MixU8(static_cast<uint8_t>(hotHyst.Update(hotMem)));
            (void)hotMem.RecordFree(MemoryTag::TempFrame, 256u);
            h.MixU8(static_cast<uint8_t>(hotHyst.Update(hotMem)));
            ReclaimPassSummary recSum{};
            (void)hotCtrl.EvaluateAndReclaim(hotMem, recSum);

            const LogField lf[1] = {{"token", "hot_secret_123", false}};
            (void)hotLog.Log(LogLevel::Info, "Hot", ErrorCode::Ok, "loc.hot", "frame tick", Span<const LogField>(lf, 1),
                             frame * 16u, frame, frame);

            MetricSnapshotEntry snap[4]{};
            uint64_t dropped = 0;
            const size_t written = hotSrv.CaptureSnapshot(snap, 4u, &dropped);
            h.MixU64(static_cast<uint64_t>(written));
            h.MixU64(dropped);
        }

        audit.hotAllocs = allocator.TotalAllocationCount() - allocsBefore;
        audit.hotFrees = allocator.TotalDeallocationCount() - freesBefore;
        Check(audit.hotAllocs == 0u && audit.hotFrees == 0u,
              "G3 HOT-PATH ZERO ALLOC: 0 allocations & 0 deallocations during 20-frame multi-subsystem loop");

        const DebugDrawFrameStats finalStats = collector.Stats();
        h.MixU64(finalStats.totalDroppedPrimitives);
        h.MixU64(finalStats.totalBudgetExceededEvents);
        h.MixU64(hotCpu.EventRing().TotalPushed());
        h.MixU64(hotLog.TotalEmitted());

        collector.Shutdown();
        Check(allocator.ActiveCount() == 0u && allocator.ActiveBytes() == 0u,
              "G3 DebugDraw Shutdown frees 100% of allocated buffers");
        Check(memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes == 0u,
              "G3 Diagnostics tag liveBytes == 0 after Shutdown");
    }
#else
    // Shipping mode: DebugDraw compiled out; verify all runtime telemetry/memory/log hot paths perform 0 allocations.
    (void)memRegistry;
    static CpuProfiler hotCpu;
    static DiagnosticsServer hotSrv;
    static GpuTimestampCorrelator hotGpu;
    static StructuredLogger hotLog;
    MemoryTagRegistry hotMem;
    MemoryPressureController hotCtrl;
    MemoryPressureHysteresis hotHyst;

    hotCpu.Reset();
    hotSrv.Reset();
    hotGpu.Reset();
    hotLog.Reset();
    (void)hotSrv.RegisterMetric(MetricDesc{1u, MetricKind::Counter, MetricUnit::Count, "hot_ctr", 4u});
    (void)hotSrv.RegisterMetric(MetricDesc{2u, MetricKind::Gauge, MetricUnit::Milliseconds, "hot_gauge", 4u});
    (void)hotSrv.RegisterMetric(MetricDesc{3u, MetricKind::Histogram, MetricUnit::Milliseconds, "hot_hist", 4u});
    (void)hotCtrl.Configure(MemoryBudgetConfig{1024u, 4096u});
    (void)hotHyst.Configure(MemoryPressureHysteresisConfig{1024u, 768u, 4096u, 3072u});

    const uint64_t allocsBefore = allocator.TotalAllocationCount();
    const uint64_t freesBefore = allocator.TotalDeallocationCount();

    int shippingEvalCount = 0;
    for (uint64_t frame = 1u; frame <= 20u; ++frame) {
        NOVA_DEBUG_DRAW_BEGIN_FRAME(dummy, ++shippingEvalCount, 0.016f);
        NOVA_DEBUG_DRAW_LINE_2D(dummy, (++shippingEvalCount, Vec2()), Vec2(), ColorRGBA8(), 0, 1u, 0u, 0.0f);
        NOVA_DEBUG_DRAW_END_FRAME(dummy);

        for (uint64_t s = 0; s < 25u; ++s) {
            const uint64_t t0 = (frame * 100u + s) * 100000u;
            const CpuScopeToken tok = hotCpu.BeginScope("Tick", frame, 1u, t0, s);
            (void)hotCpu.EndScope(tok, 1u, t0 + 150000u);
            (void)hotSrv.Counter(1u, 1);
            (void)hotSrv.Gauge(2u, static_cast<double>(s) * 0.25);
            (void)hotSrv.Sample(3u, 0.5 + static_cast<double>(s) * 0.1);
        }
        (void)hotGpu.SubmitPass(frame, static_cast<uint32_t>(frame), "Main", 0u);
        GpuReadbackResult rb{};
        rb.queryId = static_cast<uint32_t>(frame);
        rb.readbackFrameId = frame + 2u;
        rb.startTicks = frame * 1000u;
        rb.endTicks = frame * 1000u + 500u;
        rb.timestampPeriodNs = 1000.0;
        GpuPassSample gpuOut{};
        (void)hotGpu.CompleteReadback(rb, gpuOut);

        (void)hotMem.RecordAlloc(MemoryTag::TempFrame, 256u);
        h.MixU8(static_cast<uint8_t>(hotHyst.Update(hotMem)));
        (void)hotMem.RecordFree(MemoryTag::TempFrame, 256u);
        h.MixU8(static_cast<uint8_t>(hotHyst.Update(hotMem)));
        ReclaimPassSummary recSum{};
        (void)hotCtrl.EvaluateAndReclaim(hotMem, recSum);

        const LogField lf[1] = {{"token", "hot_secret_123", false}};
        (void)hotLog.Log(LogLevel::Info, "Hot", ErrorCode::Ok, "loc.hot", "frame tick", Span<const LogField>(lf, 1),
                         frame * 16u, frame, frame);

        MetricSnapshotEntry snap[4]{};
        uint64_t dropped = 0;
        const size_t written = hotSrv.CaptureSnapshot(snap, 4u, &dropped);
        h.MixU64(static_cast<uint64_t>(written));
        h.MixU64(dropped);
    }

    audit.hotAllocs = allocator.TotalAllocationCount() - allocsBefore;
    audit.hotFrees = allocator.TotalDeallocationCount() - freesBefore;
    Check(shippingEvalCount == 0, "G3 Shipping compiles out all DebugDraw macros with 0 eval");
    Check(audit.hotAllocs == 0u && audit.hotFrees == 0u,
          "G3 Shipping HOT-PATH ZERO ALLOC: 0 allocations & 0 deallocations");
    h.MixU64(hotCpu.EventRing().TotalPushed());
    h.MixU64(hotLog.TotalEmitted());
#endif

    audit.hash = h.Finish();
    return audit;
}

// ============================================================================
// Group 4: Snapshot Determinism & Order-Independence Properties
// ============================================================================
struct DeterministicReclaimCtx {
    uint64_t freeAmount = 0;
    MemoryTag tag = MemoryTag::Asset;
};

ReclaimCallbackResult DeterministicReclaimFn(void* userData, const ReclaimRequest& req,
                                             MemoryTagRegistry& registry) noexcept {
    DeterministicReclaimCtx* ctx = static_cast<DeterministicReclaimCtx*>(userData);
    ReclaimCallbackResult res{};
    res.requestedReleaseBytes = ctx->freeAmount;
    const uint64_t toFree = (ctx->freeAmount <= req.targetReleaseBytes) ? ctx->freeAmount : req.targetReleaseBytes;
    if (toFree > 0 && registry.RecordFree(ctx->tag, toFree) == ErrorCode::Ok) {
        res.reclaimedNowBytes = toFree;
    }
    res.status = ErrorCode::Ok;
    return res;
}

uint64_t RunSnapshotScenario(bool reverseRegistrationAndMergeOrder, FaultInjectingAllocator& allocator) {
    CanonicalHasher h;

    // 4.1 DiagnosticsServer snapshot (full, truncated, null/zero-cap).
    static DiagnosticsServer srv;
    srv.Reset();
    (void)srv.RegisterMetric(MetricDesc{10u, MetricKind::Counter, MetricUnit::Count, "draws", 8u});
    (void)srv.RegisterMetric(MetricDesc{20u, MetricKind::Gauge, MetricUnit::Percent, "cpu_pct", 8u});
    (void)srv.RegisterMetric(MetricDesc{30u, MetricKind::Histogram, MetricUnit::Milliseconds, "frame_ms", 8u});
    (void)srv.RegisterMetric(MetricDesc{40u, MetricKind::Counter, MetricUnit::Bytes, "unsampled_bytes", 8u});
    (void)srv.RegisterMetric(MetricDesc{50u, MetricKind::Gauge, MetricUnit::Milliseconds, "gpu_unsupported", 8u});

    (void)srv.Counter(10u, 125);
    (void)srv.Counter(10u, -25);
    (void)srv.Gauge(20u, 42.5);
    for (int i = 1; i <= 20; ++i) {
        (void)srv.Sample(30u, static_cast<double>(i) * 0.5);
    }
    (void)srv.MarkUnavailable(50u, UnavailableReason::UnsupportedBackend);

    MetricSnapshotEntry fullEntries[8]{};
    uint64_t fullDropped = 999u;
    const size_t fullWritten = srv.CaptureSnapshot(fullEntries, 8u, &fullDropped);
    Check(fullWritten == 5u && fullDropped == 0u, "G4 full CaptureSnapshot writes 5, drops 0");
    for (size_t i = 0; i < fullWritten; ++i) {
        h.MixU32(fullEntries[i].id);
        h.MixU8(static_cast<uint8_t>(fullEntries[i].kind));
        h.MixU8(static_cast<uint8_t>(fullEntries[i].unit));
        h.MixCString(fullEntries[i].name);
        h.MixMetricValue(fullEntries[i].value);
    }

    MetricSnapshotEntry truncEntries[2]{};
    uint64_t truncDropped = 0u;
    const size_t truncWritten = srv.CaptureSnapshot(truncEntries, 2u, &truncDropped);
    Check(truncWritten == 2u && truncDropped == 3u, "G4 truncated CaptureSnapshot writes 2, drops 3");
    h.MixU64(static_cast<uint64_t>(truncWritten));
    h.MixU64(truncDropped);
    for (size_t i = 0; i < truncWritten; ++i) {
        h.MixU32(truncEntries[i].id);
        h.MixMetricValue(truncEntries[i].value);
    }

    uint64_t nullDropped = 0u;
    const size_t nullWritten = srv.CaptureSnapshot(nullptr, 10u, &nullDropped);
    Check(nullWritten == 0u && nullDropped == 5u, "G4 nullptr CaptureSnapshot writes 0, drops 5");
    h.MixU64(nullDropped);

    // 4.2 Histogram merge commutativity & associativity (order-independent!).
    Histogram hA;
    Histogram hB;
    Histogram hC;
    for (uint64_t i = 0; i < 40u; ++i) {
        (void)hA.RecordMicros(100u + i * 25u);
        (void)hB.RecordMicros(2000u + i * 150u);
        (void)hC.RecordMicros(15000u + i * 500u);
    }
    Histogram merged;
    if (!reverseRegistrationAndMergeOrder) {
        merged = hA;
        merged.Merge(hB);
        merged.Merge(hC);
    } else {
        merged = hC;
        Histogram temp = hB;
        temp.Merge(hA);
        merged.Merge(temp);
    }
    h.MixHistogram(merged);

    // 4.3 MemoryPressureController priority determinism (independent of callback registration order!).
    MemoryTagRegistry mem;
    (void)mem.RecordAlloc(MemoryTag::Asset, 4096u);
    (void)mem.RecordAlloc(MemoryTag::VFX, 4096u);
    (void)mem.RecordAlloc(MemoryTag::GlyphAtlas, 4096u);

    MemoryPressureController ctrl;
    (void)ctrl.Configure(MemoryBudgetConfig{6144u, 10240u});

    DeterministicReclaimCtx ctxAsset{2048u, MemoryTag::Asset};
    DeterministicReclaimCtx ctxVfx{2048u, MemoryTag::VFX};
    DeterministicReclaimCtx ctxGlyphAtlas{4096u, MemoryTag::GlyphAtlas};
    if (!reverseRegistrationAndMergeOrder) {
        (void)ctrl.RegisterCallback(MemoryTag::Asset, 10, "Asset", &DeterministicReclaimFn, &ctxAsset);
        (void)ctrl.RegisterCallback(MemoryTag::VFX, 20, "VFX", &DeterministicReclaimFn, &ctxVfx);
        (void)ctrl.RegisterCallback(MemoryTag::GlyphAtlas, 30, "GlyphAtlas", &DeterministicReclaimFn, &ctxGlyphAtlas);
    } else {
        (void)ctrl.RegisterCallback(MemoryTag::GlyphAtlas, 30, "GlyphAtlas", &DeterministicReclaimFn, &ctxGlyphAtlas);
        (void)ctrl.RegisterCallback(MemoryTag::VFX, 20, "VFX", &DeterministicReclaimFn, &ctxVfx);
        (void)ctrl.RegisterCallback(MemoryTag::Asset, 10, "Asset", &DeterministicReclaimFn, &ctxAsset);
    }
    ReclaimPassSummary pass{};
    Check(ctrl.EvaluateAndReclaim(mem, pass) == ErrorCode::Ok, "G4 deterministic EvaluateAndReclaim ok");
    h.MixU8(static_cast<uint8_t>(pass.levelBefore));
    h.MixU8(static_cast<uint8_t>(pass.levelAfter));
    h.MixU64(pass.cpuLiveBeforeBytes);
    h.MixU64(pass.cpuLiveAfterBytes);
    h.MixU64(pass.totalRequestedReleaseBytes);
    h.MixU64(pass.totalReclaimedNowBytes);
    h.MixU32(pass.callbacksInvoked);
    for (uint32_t i = 0; i < pass.callbacksInvoked; ++i) {
        h.MixCString(pass.entries[i].name);
        h.MixI32(pass.entries[i].priority);
        h.MixU64(pass.entries[i].reclaimedNowBytes);
    }

    const MemoryDomainSnapshot memSnap = mem.CaptureSnapshot();
    h.MixBool(memSnap.allBalanced);
    h.MixU64(memSnap.global.cpuLiveBytes);
    h.MixU64(memSnap.global.cpuHighWaterBytes);
    for (size_t i = 0; i < kMemoryTagCount; ++i) {
        h.MixU64(memSnap.tags[i].allocatedBytesTotal);
        h.MixU64(memSnap.tags[i].freedBytesTotal);
        h.MixU64(memSnap.tags[i].liveBytes);
        h.MixU64(memSnap.tags[i].highWaterBytes);
    }

    // 4.4 FailureCaptureBuffer & CrashMarker determinism.
    static FailureCaptureBuffer cap;
    cap.Reset();
    FailureCaptureInput fin{};
    fin.errorCode = ErrorCode::DeviceLost;
    fin.signalOrExceptionCode = -11;
    fin.frameId = 1234u;
    fin.simTick = 5678u;
    fin.worldKey = 42u;
    fin.memoryHighWaterBytes = 987654u;
    fin.diagnosticsSelfBytes = 65536u;
    fin.buildId = "harden-diag-1.0";
    fin.rawMessage = "crash token=secret_xyz path=/Users/dev/secret.txt";
    Check(cap.CaptureSignalSafe(fin), "G4 FailureCaptureBuffer deterministic capture");
    h.MixBytes(cap.SerializedSummary().Data(), cap.SerializedSummary().Size());

    CrashMarkerRecord marker{};
    CrashMarkerStateMachine::BeginSession(marker, 777u, "harden-diag-1.0");
    CrashMarkerStateMachine::MarkConfirmedCrash(marker, ErrorCode::DeviceLost, 5678u);
    h.MixU64(marker.checksum);
    h.MixU8(static_cast<uint8_t>(CrashMarkerStateMachine::ClassifyResidualMarker(marker, PlatformExitEvidence{})));

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    // 4.5 DebugDraw snapshot determinism.
    DebugDrawCollector dd;
    DebugDrawBudget b{};
    b.maxLines2D = 16u;
    b.maxRects2D = 8u;
    b.maxCircles2D = 8u;
    b.maxMarkers2D = 8u;
    Check(dd.Initialize(allocator.Context(), b, nullptr) == ErrorCode::Ok, "G4 DebugDraw init");
    dd.BeginFrame(1u, 0.016f);
    for (int i = 0; i < 20; ++i) {
        (void)dd.Draw2D().Line(Vec2(static_cast<float>(i), 1.0f), Vec2(static_cast<float>(i), 2.0f),
                               ColorRGBA8(10, 20, 30), DebugDrawSpace::World, static_cast<uint64_t>(i % 2 + 1), 0u,
                               (i % 3 == 0) ? 0.05f : 0.0f);
    }
    dd.EndFrame();
    dd.BeginFrame(2u, 0.02f);
    dd.ClearWorld(2u);
    dd.EndFrame();
    const DebugDrawFrameStats ds = dd.Stats();
    h.MixU32(ds.lines2DCount);
    h.MixU64(ds.totalDroppedPrimitives);
    h.MixU64(ds.totalBudgetExceededEvents);
    for (size_t i = 0; i < dd.Lines2D().Size(); ++i) {
        h.MixF32(dd.Lines2D()[i].a.x);
        h.MixF32(dd.Lines2D()[i].remainingSec);
        h.MixU64(dd.Lines2D()[i].worldKey);
    }
    dd.Shutdown();
#else
    (void)allocator;
#endif

    return h.Finish();
}

uint64_t TestG4SnapshotDeterminism(FaultInjectingAllocator& allocator) {
    const uint64_t runA = RunSnapshotScenario(false, allocator);
    const uint64_t runB = RunSnapshotScenario(false, allocator);
    const uint64_t runPermuted = RunSnapshotScenario(true, allocator);
    Check(runA == runB, "G4 repeated snapshot runs produce bit-exact identical hash");
    Check(runA == runPermuted, "G4 permuted Histogram merge & Reclaim callback order produce identical hash");
    return runA;
}

// ============================================================================
// Group 5: Log Redaction, Rate-Limit Eviction, Crash Marker Tamper & Assert Tiers
// ============================================================================
uint64_t TestG5RedactionAndCrashGuards() {
    CanonicalHasher h;

    // 5.1 RedactText boundary buffers (cap=0, cap=1, tiny cap=8, empty, null) + word-boundary non-false-positives.
    char tinyBuf[12];
    memset(tinyBuf, 'X', sizeof(tinyBuf));
    RedactionStats rs{};
    Check(RedactText("token=secret", tinyBuf, 0u, &rs) == 0u, "G5 RedactText cap=0 returns 0");
    Check(tinyBuf[0] == 'X', "G5 RedactText cap=0 writes zero bytes");

    Check(RedactText("token=secret", tinyBuf, 1u, &rs) == 0u && tinyBuf[0] == '\0' && tinyBuf[1] == 'X',
          "G5 RedactText cap=1 writes only NUL without overflow");

    memset(tinyBuf, 'Z', sizeof(tinyBuf));
    const size_t n8 = RedactText("token=supersecretvalue", tinyBuf, 8u, nullptr);
    Check(n8 == 7u && tinyBuf[7] == '\0' && tinyBuf[8] == 'Z',
          "G5 RedactText cap=8 truncates safely, NUL-terminates, zero canary corruption");

    char out[512]{};
    Check(RedactText(StringView(nullptr, 0u), out, sizeof(out), nullptr) == 0u && out[0] == '\0',
          "G5 RedactText null StringView safe");

    // Quoted password with escaped quotes & case-insensitive secrets + non-sensitive lookalikes.
    rs = RedactionStats{};
    const char* tricky =
            "AUTHORIZATION: BEARER tok_ABC_123 API_KEY=ak_999 JWT=eyJ.abc.def "
            "password=\"p\\\"w with space\" IBAN=DE89370400440532013000 PAN=4532015112830366 "
            "C:/users/evan/file.txt /HOME/frank/key "
            "my_token=safe_val rechat=safe_chat prefix/users/not_root";
    const size_t trickyLen = RedactText(tricky, out, sizeof(out), &rs);
    const StringView trickyView(out, trickyLen);
    Check(!ContainsSubstring(trickyView, "tok_ABC_123") && !ContainsSubstring(trickyView, "ak_999") &&
                  !ContainsSubstring(trickyView, "eyJ.abc.def") && !ContainsSubstring(trickyView, "with space") &&
                  !ContainsSubstring(trickyView, "DE893704") && !ContainsSubstring(trickyView, "45320151") &&
                  !ContainsSubstring(trickyView, "evan") && !ContainsSubstring(trickyView, "frank"),
          "G5 all case-insensitive/quoted/path secrets redacted");
    Check(ContainsSubstring(trickyView, "my_token=safe_val") && ContainsSubstring(trickyView, "rechat=safe_chat") &&
                  ContainsSubstring(trickyView, "prefix/users/not_root"),
          "G5 word-boundary lookalikes preserved without false-positive redaction");
    Check(rs.Total() >= 8u, "G5 RedactionStats counts >= 8 redactions");
    h.MixBytes(trickyView.Data(), trickyView.Size());
    h.MixU32(rs.Total());

    // 5.2 StructuredLogger: >32 distinct keys evicting rate-limit table + >32 records ring wrap + backwards timestamp.
    static StructuredLogger logger;
    logger.Reset();
    logger.SetWebConsoleSinkEnabled(false);
    logger.ConfigureRateLimit(RateLimitConfig{1000u, 2u});
    for (uint32_t i = 0; i < 40u; ++i) {
        char cat[24]{};
        snprintf(cat, sizeof(cat), "Cat_%02u", static_cast<unsigned>(i));
        Check(logger.Log(LogLevel::Warn, cat, ErrorCode::IOError, "loc.k", "event", Span<const LogField>(),
                         1000u + i, i, i),
              "G5 distinct category emits and evicts rate-limit slots cleanly");
    }
    Check(logger.TotalEmitted() == 40u && logger.RecordCount() == StructuredLogger::kMaxRecords,
          "G5 StructuredLogger ring caps at 32 records with 40 total emitted");
    const Optional<LogRecord> rec0 = logger.RecordAt(0u);
    const Optional<LogRecord> rec31 = logger.RecordAt(31u);
    Check(rec0.HasValue() && rec31.HasValue() && strcmp(rec0.Value().category, "Cat_08") == 0 &&
                  strcmp(rec31.Value().category, "Cat_39") == 0,
          "G5 StructuredLogger ring preserves FIFO window Cat_08..Cat_39");
    Check(!logger.RecordAt(32u).HasValue(), "G5 StructuredLogger RecordAt(32) is empty");

    // Backwards timestamp within same key MUST NOT unsigned-underflow into window rollover.
    Check(logger.Log(LogLevel::Warn, "Cat_39", ErrorCode::IOError, "loc.k", "event", Span<const LogField>(), 500u, 41u,
                     41u),
          "G5 backwards timestamp allows 2nd duplicate within maxDuplicates=2");
    Check(!logger.Log(LogLevel::Warn, "Cat_39", ErrorCode::IOError, "loc.k", "event", Span<const LogField>(), 400u, 42u,
                      42u),
          "G5 backwards timestamp does not falsely reset rate-limit window (3rd suppressed)");

    // Sink delivery, suppression filtering, reentrant sink detach, and RecordAt value-copy isolation after overwrite.
    {
        struct HardenSinkState {
            StructuredLogger* log = nullptr;
            uint32_t count = 0u;
            bool reenter = false;
            bool reenteredClean = false;
        };
        const auto sinkFn = [](void* ud, const LogRecord& rec) noexcept {
            auto* st = static_cast<HardenSinkState*>(ud);
            ++st->count;
            if (st->reenter && st->log != nullptr) {
                st->reenter = false;
                LogRecord copy{};
                st->reenteredClean = st->log->CopyRecordAt(st->log->RecordCount() - 1u, copy) &&
                                     strcmp(copy.category, rec.category) == 0;
                st->log->SetSink(nullptr, nullptr);
            }
        };
        HardenSinkState sinkSt{&logger, 0u, true, false};
        logger.SetSink(sinkFn, &sinkSt);
        Check(logger.Log(LogLevel::Error, "SinkHard", ErrorCode::InvalidState, "loc.sh", "token=SECRET_HARDEN", {},
                         2500u, 43u, 43u),
              "G5 StructuredLogger sink callback fires on emit");
        Check(sinkSt.count == 1u && sinkSt.reenteredClean,
              "G5 StructuredLogger reentrant CopyRecordAt/SetSink inside sink does not deadlock");
        // rec0 snapshot remains Cat_08 even though ring advanced past it!
        Check(rec0.HasValue() && strcmp(rec0.Value().category, "Cat_08") == 0,
              "G5 RecordAt snapshot remains isolated after subsequent ring wrap");
#if NOVA_DIAG_IS_SHIPPING
        logger.SetWebConsoleSinkEnabled(true);
        Check(!logger.IsWebConsoleSinkEnabled(), "G5 Shipping keeps Web dev-console sink permanently disabled");
#else
        logger.SetWebConsoleSinkEnabled(true);
        Check(logger.IsWebConsoleSinkEnabled(), "G5 Dev Web dev-console sink toggles on");
        logger.SetWebConsoleSinkEnabled(false);
        Check(!logger.IsWebConsoleSinkEnabled(), "G5 Dev Web dev-console sink toggles off");
#endif
    }
    h.MixU64(logger.TotalEmitted());
    h.MixU64(logger.TotalSuppressedDuplicates());

    // 5.3 FailureCaptureBuffer: INT32_MIN signal formatting (no signed negation UB) + oversized message truncation.
    static FailureCaptureBuffer cap;
    cap.Reset();
    char hugeMsg[700];
    memset(hugeMsg, 'A', sizeof(hugeMsg));
    memcpy(hugeMsg, "token=secret_head ", 18);
    hugeMsg[sizeof(hugeMsg) - 1] = '\0';
    FailureCaptureInput in{};
    in.errorCode = ErrorCode::InternalError;
    in.signalOrExceptionCode = INT32_MIN;
    in.frameId = UINT64_MAX;
    in.simTick = 1u;
    in.worldKey = 2u;
    in.buildId = "build-int32min";
    in.rawMessage = StringView(hugeMsg, sizeof(hugeMsg) - 1);
    Check(cap.CaptureSignalSafe(in), "G5 FailureCaptureBuffer latches INT32_MIN & oversized msg");
    Check(ContainsSubstring(cap.SerializedSummary(), "signal=-2147483648"),
          "G5 PutI32 formats INT32_MIN accurately without UB");
    Check(!ContainsSubstring(cap.SerializedSummary(), "secret_head"),
          "G5 oversized rawMessage still redacts leading secret");
    for (int i = 0; i < 10; ++i) {
        Check(!cap.CaptureSignalSafe(in), "G5 subsequent FailureCaptureBuffer calls return false");
    }
    Check(cap.SubsequentAttemptCount() == 10u, "G5 SubsequentAttemptCount == 10");
    cap.Reset();
    Check(!cap.HasCapturedFailure() && cap.SubsequentAttemptCount() == 0u, "G5 Reset re-arms FailureCaptureBuffer");
    h.MixU64(static_cast<uint64_t>(cap.HasCapturedFailure() ? 1u : 0u));

    // 5.4 CrashMarkerStateMachine precedence & single-bit tamper detection across every field.
    CrashMarkerRecord base{};
    CrashMarkerStateMachine::BeginSession(base, 0x123456789ABCDEF0ull, "nova-harden");
    Check(CrashMarkerStateMachine::VerifyIntegrity(base), "G5 valid CrashMarker passes VerifyIntegrity");

    // Precedence: ConfirmedCrash > OsMemoryTermination > UserClosed > UnknownInterrupt.
    PlatformExitEvidence allEvidence{};
    allEvidence.hasNativeCrashReport = true;
    allEvidence.osReportedOomKill = true;
    allEvidence.userInitiatedClose = true;
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(base, allEvidence) == CrashMarkerOutcome::ConfirmedCrash,
          "G5 ConfirmedCrash has highest precedence");
    allEvidence.hasNativeCrashReport = false;
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(base, allEvidence) == CrashMarkerOutcome::OsMemoryTermination,
          "G5 OsMemoryTermination beats UserClosed");
    allEvidence.osReportedOomKill = false;
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(base, allEvidence) == CrashMarkerOutcome::UserClosed,
          "G5 UserClosed beats UnknownInterrupt");
    allEvidence.userInitiatedClose = false;
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(base, allEvidence) == CrashMarkerOutcome::UnknownInterrupt,
          "G5 bare residual marker classifies as UnknownInterrupt");

    // Single-bit tamper test across key fields.
    CrashMarkerRecord tampered = base;
    tampered.magic ^= 1u;
    Check(!CrashMarkerStateMachine::VerifyIntegrity(tampered), "G5 tamper magic rejected");
    tampered = base;
    tampered.version ^= 1u;
    Check(!CrashMarkerStateMachine::VerifyIntegrity(tampered), "G5 tamper version rejected");
    tampered = base;
    tampered.sessionId ^= 1u;
    Check(!CrashMarkerStateMachine::VerifyIntegrity(tampered), "G5 tamper sessionId rejected");
    tampered = base;
    tampered.buildId[0] ^= 1;
    Check(!CrashMarkerStateMachine::VerifyIntegrity(tampered), "G5 tamper buildId rejected");
    tampered = base;
    tampered.lastTick ^= 1u;
    Check(!CrashMarkerStateMachine::VerifyIntegrity(tampered), "G5 tamper lastTick rejected");
    tampered = base;
    tampered.cleanShutdown = 1u;
    Check(!CrashMarkerStateMachine::VerifyIntegrity(tampered) &&
                  CrashMarkerStateMachine::ClassifyResidualMarker(tampered, PlatformExitEvidence{}) ==
                          CrashMarkerOutcome::UnknownInterrupt,
          "G5 tampered cleanShutdown rejected and falls back to UnknownInterrupt");

    // 5.5 Round 7 diag_profile assert redaction, macro short-circuiting, handler sanitization & identity guards.
    {
        struct CaptureAssertState {
            uint32_t calls = 0u;
            AssertEvent lastEvent{};
            AssertAction returnAction = AssertAction::Continue;
            bool userDataMatched = false;
        };
        const auto captureHandler = [](void* ud, const AssertEvent& ev) noexcept -> AssertAction {
            auto* st = static_cast<CaptureAssertState*>(ud);
            ++st->calls;
            st->lastEvent = ev;
            st->userDataMatched = (ud != nullptr);
            return st->returnAction;
        };

        // 5.5a SetAssertHandler(nullptr, nonNull) clears handler & stale userData cleanly.
        int staleTag = 42;
        SetAssertHandler(nullptr, &staleTag);
        ResetAssertStats();
        const ErrorCode coerced = NOVA_VERIFY(false, ErrorCode::Ok, "coerce ok error code");
        Check(coerced == ErrorCode::InternalError, "G5 NOVA_VERIFY(false, ErrorCode::Ok) coerces to InternalError");
        Check(GetAssertStats().verifyFailures == 1u, "G5 NOVA_VERIFY failure recorded");

        // 5.5b Macro short-circuiting on TRUE condition (no message / errCode side effects!).
        CaptureAssertState st{};
        SetAssertHandler(captureHandler, &st);
        ResetAssertStats();

        int assertExprEval = 0;
        int assertMsgEval = 0;
        NOVA_ASSERT((++assertExprEval, true), (++assertMsgEval, "must_not_eval"));
        Check(assertExprEval == 1 && assertMsgEval == 0 && st.calls == 0u && GetAssertStats().assertFailures == 0u,
              "G5 R7 NOVA_ASSERT(true, msg) evaluates expr once and short-circuits msg");

        int verifyExprEval = 0;
        int verifyErrEval = 0;
        int verifyMsgEval = 0;
        const ErrorCode vTrue = NOVA_VERIFY((++verifyExprEval, true), (++verifyErrEval, ErrorCode::InvalidArgument),
                                            (++verifyMsgEval, "must_not_eval"));
        Check(vTrue == ErrorCode::Ok && verifyExprEval == 1 && verifyErrEval == 0 && verifyMsgEval == 0 &&
                      st.calls == 0u && GetAssertStats().verifyFailures == 0u,
              "G5 R7 NOVA_VERIFY(true, err, msg) returns Ok and short-circuits errCode and msg");

        // 5.5c Macro behavior on FALSE condition across Development vs Shipping.
        assertExprEval = 0;
        assertMsgEval = 0;
        NOVA_ASSERT((++assertExprEval, false), (++assertMsgEval, "assert_failed_msg"));
        Check(assertExprEval == 1 && st.calls == 1u && st.userDataMatched && GetAssertStats().assertFailures == 1u &&
                      st.lastEvent.tier == AssertTier::Assert,
              "G5 R7 NOVA_ASSERT(false, msg) evaluates expr once and invokes handler");
#if NOVA_DIAG_IS_SHIPPING
        Check(assertMsgEval == 0 && st.lastEvent.redacted && st.lastEvent.expression == nullptr &&
                      st.lastEvent.file == nullptr && st.lastEvent.line == 0u && st.lastEvent.message == nullptr,
              "G5 R7 Shipping NOVA_ASSERT short-circuits msg and redacts all event metadata");
#else
        Check(assertMsgEval == 1 && !st.lastEvent.redacted && st.lastEvent.expression != nullptr &&
                      st.lastEvent.file != nullptr && st.lastEvent.line > 0u && st.lastEvent.message != nullptr &&
                      strcmp(st.lastEvent.message, "assert_failed_msg") == 0,
              "G5 R7 Dev NOVA_ASSERT evaluates msg once and preserves unredacted event metadata");
#endif

        verifyExprEval = 0;
        verifyErrEval = 0;
        verifyMsgEval = 0;
        const ErrorCode vFalse = NOVA_VERIFY((++verifyExprEval, false), (++verifyErrEval, ErrorCode::InvalidState),
                                             (++verifyMsgEval, "verify_failed_msg"));
        Check(vFalse == ErrorCode::InvalidState && verifyExprEval == 1 && verifyErrEval == 1 && st.calls == 2u &&
                      GetAssertStats().verifyFailures == 1u && st.lastEvent.tier == AssertTier::Verify &&
                      st.lastEvent.errorCode == ErrorCode::InvalidState,
              "G5 R7 NOVA_VERIFY(false, err, msg) evaluates expr & errCode once and returns errCode");
#if NOVA_DIAG_IS_SHIPPING
        Check(verifyMsgEval == 0 && st.lastEvent.redacted && st.lastEvent.expression == nullptr &&
                      st.lastEvent.file == nullptr && st.lastEvent.line == 0u && st.lastEvent.message == nullptr,
              "G5 R7 Shipping NOVA_VERIFY short-circuits msg and redacts all event metadata");
#else
        Check(verifyMsgEval == 1 && !st.lastEvent.redacted && st.lastEvent.expression != nullptr &&
                      st.lastEvent.file != nullptr && st.lastEvent.line > 0u && st.lastEvent.message != nullptr &&
                      strcmp(st.lastEvent.message, "verify_failed_msg") == 0,
              "G5 R7 Dev NOVA_VERIFY evaluates msg once and preserves unredacted event metadata");
#endif

        // 5.5d NOVA_DEBUG_ASSERT is compiled out in Development & Shipping (0 expr/msg eval).
        int dbgExprEval = 0;
        int dbgMsgEval = 0;
        NOVA_DEBUG_ASSERT((++dbgExprEval, false), (++dbgMsgEval, "dbg_must_not_eval"));
#if NOVA_DIAG_IS_DEBUG
        Check(dbgExprEval == 1 && dbgMsgEval == 1 && GetAssertStats().debugAssertFailures == 1u,
              "G5 R7 Debug NOVA_DEBUG_ASSERT active");
#else
        Check(dbgExprEval == 0 && dbgMsgEval == 0 && GetAssertStats().debugAssertFailures == 0u,
              "G5 R7 Dev/Shipping NOVA_DEBUG_ASSERT stripped with 0 expr/msg evaluation");
#endif

        // 5.5e Direct ReportAssertFailure redaction, invalid AssertTier fallback & invalid AssertAction fallback.
        st.returnAction = static_cast<AssertAction>(99u);
        AssertEvent directEv{};
        directEv.tier = static_cast<AssertTier>(99u);
        directEv.errorCode = ErrorCode::IOError;
        directEv.expression = "raw_expr";
        directEv.file = "raw_file.cpp";
        directEv.line = 777u;
        directEv.message = "raw_secret_msg";
        directEv.redacted = false;
        const AssertStats beforeDirect = GetAssertStats();
        const AssertAction returnedAction = ReportAssertFailure(directEv);
        const AssertStats afterDirect = GetAssertStats();
        Check(afterDirect.assertFailures == beforeDirect.assertFailures + 1u,
              "G5 R7 unknown AssertTier falls back safely to assertFailures");
#if NOVA_DIAG_IS_SHIPPING
        Check(returnedAction == AssertAction::Degrade && afterDirect.degradeEvents == beforeDirect.degradeEvents + 1u &&
                      st.lastEvent.redacted && st.lastEvent.expression == nullptr && st.lastEvent.file == nullptr &&
                      st.lastEvent.line == 0u && st.lastEvent.message == nullptr,
              "G5 R7 Shipping ReportAssertFailure forces redaction & coerces invalid AssertAction to Degrade");
#else
        Check(returnedAction == AssertAction::Continue &&
                      afterDirect.breakRequests == beforeDirect.breakRequests &&
                      afterDirect.degradeEvents == beforeDirect.degradeEvents && !st.lastEvent.redacted &&
                      st.lastEvent.line == 777u,
              "G5 R7 Dev ReportAssertFailure preserves metadata & coerces invalid AssertAction to Continue");
#endif
        SetAssertHandler(nullptr, nullptr);
        h.MixU32(static_cast<uint32_t>(coerced));
        h.MixU32(static_cast<uint32_t>(returnedAction));
        h.MixU64(afterDirect.assertFailures);
        h.MixU64(afterDirect.verifyFailures);
        h.MixU64(afterDirect.degradeEvents);

        // 5.5f SessionIdentity & 64-bit lossless sessionId split/combine validation.
        const uint64_t sid = UINT64_C(0xFEDCBA9876543211);
        const SessionIdParts parts = SplitSessionId64(sid);
        Check(IsValidSessionId(sid) && !IsValidSessionId(0u) && CombineSessionId64(parts.low, parts.high) == sid,
              "G5 R7 64-bit sessionId split/combine lossless and rejects 0");
        char maxId[kMaxIdentifierLength + 2u]{};
        memset(maxId, 'a', kMaxIdentifierLength + 1u);
        const char nulId[4] = {'g', '\0', 'i', 'd'};
        Check(IsValidBuildId(StringView(maxId, kMaxIdentifierLength)) &&
                      !IsValidBuildId(StringView(maxId, kMaxIdentifierLength + 1u)) &&
                      !IsValidBuildId(StringView("", 0u)) && !IsValidGameId(StringView(nulId, 4u)) &&
                      !IsValidGameId(StringView("bad\nid")) && !IsValidGameId(StringView("bad\rid")),
              "G5 R7 IsValidBuildId/GameId enforce 1..63 byte and control-char bounds");
        Check(ValidateSessionIdentity(SessionIdentity{"com.nova.game", "build-1.0", sid}) == ErrorCode::Ok &&
                      ValidateSessionIdentity(SessionIdentity{"com.nova.game", "build-1.0", 0u}) ==
                              ErrorCode::InvalidArgument &&
                      ValidateSessionIdentity(SessionIdentity{"", "build-1.0", sid}) == ErrorCode::InvalidArgument &&
                      ValidateSessionIdentity(SessionIdentity{"com.nova.game", "", sid}) == ErrorCode::InvalidArgument,
              "G5 R7 ValidateSessionIdentity enforces valid gameId, buildId, and non-zero sessionId");
        h.MixU64(CombineSessionId64(parts.low, parts.high));
    }

    return h.Finish();
}

} // namespace

int main() {
    FaultInjectingAllocator allocator;
    MemoryTagRegistry memRegistry;

    const uint64_t g1Hash = TestG1CounterOverflowAndSaturation();
    const uint64_t g2Hash = TestG2ScopeImbalanceGuards();
    const HotPathAudit g3Audit = TestG3ZeroAllocHotPath(allocator, memRegistry);
    const uint64_t g4Hash = TestG4SnapshotDeterminism(allocator);
    const uint64_t g5Hash = TestG5RedactionAndCrashGuards();

    CanonicalHasher overall;
    overall.MixU64(g1Hash);
    overall.MixU64(g2Hash);
    overall.MixU64(g3Audit.hash);
    overall.MixU64(g4Hash);
    overall.MixU64(g5Hash);
    const uint64_t overallHash = overall.Finish();

    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes() + allocator.InvalidDeallocationCount() +
                           allocator.CrossContextDeallocationCount();
    Check(leaks == 0u, "GLOBAL zero Foundation allocator leaks");
    Check(memRegistry.VerifyAllBalances(), "GLOBAL MemoryTagRegistry balanced");

    printf("HARDEN_DIAG_HASHES profile=%s g1=%016llx g2=%016llx g3=%016llx g4=%016llx g5=%016llx overall=%016llx\n",
           BuildProfileName(CurrentBuildProfile()), static_cast<unsigned long long>(g1Hash),
           static_cast<unsigned long long>(g2Hash), static_cast<unsigned long long>(g3Audit.hash),
           static_cast<unsigned long long>(g4Hash), static_cast<unsigned long long>(g5Hash),
           static_cast<unsigned long long>(overallHash));
    printf("HARDEN_DIAG_SUMMARY profile=%s groups=5 checks=%d failures=%d leaks=%llu hot_allocs=%llu hot_frees=%llu\n",
           BuildProfileName(CurrentBuildProfile()), g_checks, g_failures, static_cast<unsigned long long>(leaks),
           static_cast<unsigned long long>(g3Audit.hotAllocs), static_cast<unsigned long long>(g3Audit.hotFrees));

    return (g_failures == 0 && leaks == 0u && g3Audit.hotAllocs == 0u && g3Audit.hotFrees == 0u) ? 0 : 1;
}
