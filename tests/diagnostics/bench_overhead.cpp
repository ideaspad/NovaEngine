#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#include "diagnostics.hpp"
#include "math/pcg32.hpp"
#include "memory/allocator.hpp"

namespace {

using namespace nova;
using namespace nova::diag;

struct HostClock {
    uint64_t freq = UINT64_C(1000000000);

    HostClock() noexcept = default;

    [[nodiscard]] uint64_t NowNs() const noexcept {
        constexpr uint64_t kNsPerSec = UINT64_C(1000000000);
        struct timespec ts{};
        if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0 || ts.tv_sec < 0 || ts.tv_nsec < 0) {
            return 0u;
        }
        const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
        const uint64_t nsec = static_cast<uint64_t>(ts.tv_nsec);
        if (sec > UINT64_MAX / kNsPerSec) {
            return UINT64_MAX;
        }
        const uint64_t secNs = sec * kNsPerSec;
        return nsec > UINT64_MAX - secNs ? UINT64_MAX : (secNs + nsec);
    }
};

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
uint64_t HostClockThunk(void* userData) noexcept {
    return userData != nullptr ? static_cast<const HostClock*>(userData)->NowNs() : 0u;
}
#endif

// Deterministic baseline workload shared identically across ON / OFF / Shipping modes.
uint64_t RunBaselineWorkload(uint64_t frameIndex, uint32_t entityCount) noexcept {
    Pcg32 rng(UINT64_C(0x123456789ABCDEF0) ^ (frameIndex * UINT64_C(0x9E3779B97F4A7C15)), UINT64_C(1));
    uint64_t acc = 0;
    for (uint32_t i = 0; i < entityCount; ++i) {
        const uint32_t v = rng.NextU32();
        acc = (acc * UINT64_C(1099511628211)) ^ static_cast<uint64_t>(v);
    }
    return acc;
}

void SortDoubles(double* values, size_t count) noexcept {
    if (values == nullptr || count < 2u) {
        return;
    }
    for (size_t i = 1; i < count; ++i) {
        const double key = values[i];
        size_t j = i;
        while (j > 0 && values[j - 1] > key) {
            values[j] = values[j - 1];
            --j;
        }
        values[j] = key;
    }
}

[[nodiscard]] uint64_t TotalLeaks(const HeapAllocator& allocator) noexcept {
    const uint64_t activeCount = allocator.ActiveCount();
    const uint64_t activeBytes = allocator.ActiveBytes();
    return activeBytes > UINT64_MAX - activeCount ? UINT64_MAX : (activeCount + activeBytes);
}

[[nodiscard]] bool AllocatorClean(const HeapAllocator& allocator) noexcept {
    return allocator.ActiveCount() == 0u && allocator.ActiveBytes() == 0u &&
           allocator.InvalidDeallocationCount() == 0u && allocator.CrossContextDeallocationCount() == 0u &&
           allocator.FailureCount() == 0u;
}

struct ModeBenchResult {
    static constexpr uint32_t kMaxRounds = 16u;

    const char* modeName = "";
    Histogram frameHistogram{};
    uint64_t checksum = 0;
    uint64_t diagSelfBytes = 0;
    uint32_t rounds = 0;
    uint32_t framesPerRound = 0;
    uint32_t outlierRoundsRetained = 0;
    double roundAvgMs[kMaxRounds]{};
    bool roundIsOutlier[kMaxRounds]{};
    bool ok = false;
};

ModeBenchResult RunBenchMode(const char* modeName, bool enableDiagnostics, HostClock& clock,
                             HeapAllocator& allocator) noexcept {
    constexpr uint32_t kRounds = 12;
    constexpr uint32_t kFramesPerRound = 15;
    constexpr uint32_t kDebugLinesPerFrame = 10000;
    constexpr uint32_t kEntitiesPerFrame = 1024;
    constexpr uint64_t kExpectedSamples = static_cast<uint64_t>(kRounds) * static_cast<uint64_t>(kFramesPerRound);
    static_assert(kRounds > 0u && kRounds <= ModeBenchResult::kMaxRounds);
    static_assert(kFramesPerRound > 0u);

    ModeBenchResult result{};
    result.modeName = modeName != nullptr ? modeName : "";
    result.rounds = kRounds;
    result.framesPerRound = kFramesPerRound;
    bool allOpsOk = true;

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    static CpuProfiler cpuProfiler;
    static DiagnosticsServer server;
    cpuProfiler.Reset();
    cpuProfiler.SetEnabled(enableDiagnostics);
    cpuProfiler.SetOverflowPolicy(RingOverflowPolicy::OverwriteOldest);
    server.Reset();
    MetricDesc lineMetric{};
    lineMetric.id = 1u;
    lineMetric.kind = MetricKind::Counter;
    lineMetric.unit = MetricUnit::Count;
    lineMetric.name = "debug_lines";
    if (server.RegisterMetric(lineMetric) != ErrorCode::Ok) {
        allOpsOk = false;
    }
#endif

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    static MemoryTagRegistry memRegistry;
    memRegistry.Reset();
    DebugDrawCollector collector;
    DebugDrawBudget budget{};
    budget.maxLines2D = kDebugLinesPerFrame;
    budget.maxRects2D = 128;
    budget.maxCircles2D = 64;
    budget.maxMarkers2D = 64;
    if (collector.Initialize(allocator.Context(), budget, &memRegistry) != ErrorCode::Ok ||
        !collector.IsInitialized()) {
        allOpsOk = false;
    }
    collector.SetEnabled(enableDiagnostics);
    result.diagSelfBytes = collector.AllocatedBytes();
    if (result.diagSelfBytes == 0u || !memRegistry.VerifyAllBalances()) {
        allOpsOk = false;
    }
#else
    (void)allocator;
    result.diagSelfBytes = 0;
#endif

#if !NOVA_DIAG_ENABLE_HEAVY_TRACE && !NOVA_DIAG_ENABLE_DEBUG_DRAW
    (void)enableDiagnostics;
#endif

    uint64_t globalFrame = 0;
    uint64_t accChecksum = 0;

    for (uint32_t r = 0; r < kRounds; ++r) {
        double roundTotalMs = 0.0;
        for (uint32_t f = 0; f < kFramesPerRound; ++f) {
            ++globalFrame;
            const uint64_t t0 = clock.NowNs();

            {
                NOVA_PROFILE_SCOPE(cpuProfiler, "FrameWork", globalFrame, 1u, &HostClockThunk, &clock);
                accChecksum ^= RunBaselineWorkload(globalFrame, kEntitiesPerFrame);
            }

            {
                NOVA_PROFILE_SCOPE(cpuProfiler, "DebugDrawSubmit", globalFrame, 1u, &HostClockThunk, &clock);
                NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, globalFrame, 0.016f);
                for (uint32_t i = 0; i < kDebugLinesPerFrame; ++i) {
                    NOVA_DEBUG_DRAW_LINE_2D(collector, Vec2(static_cast<float>(i) * 0.25f, 0.0f),
                                            Vec2(static_cast<float>(i) * 0.25f + 1.0f, 8.0f), ColorRGBA8(64, 200, 255),
                                            DebugDrawSpace::World, 1u, 0u, 0.0f);
                }
                NOVA_DEBUG_DRAW_END_FRAME(collector);
            }

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
            if (enableDiagnostics) {
                if (server.Counter(1u, static_cast<int64_t>(kDebugLinesPerFrame)) != ErrorCode::Ok) {
                    allOpsOk = false;
                }
            }
#endif

            const uint64_t t1 = clock.NowNs();
            const double frameMs = static_cast<double>(t1 >= t0 ? (t1 - t0) : 0u) / 1000000.0;
            NOVA_PROFILE_FRAME(cpuProfiler, globalFrame, frameMs);
            if (!isfinite(frameMs) || frameMs < 0.0 || !result.frameHistogram.RecordMs(frameMs)) {
                allOpsOk = false;
            }
            roundTotalMs += frameMs;
        }
        result.roundAvgMs[r] = roundTotalMs / static_cast<double>(kFramesPerRound);
    }

    // Identify unstable/outlier rounds WITHOUT discarding them from raw samples or Histogram!
    double sortedRounds[ModeBenchResult::kMaxRounds]{};
    for (uint32_t r = 0; r < kRounds; ++r) {
        sortedRounds[r] = result.roundAvgMs[r];
    }
    SortDoubles(sortedRounds, kRounds);
    const double medianRoundMs = sortedRounds[kRounds / 2u];
    const double relThreshold = medianRoundMs * 1.25;
    const double absThreshold = medianRoundMs + 0.015;
    const double outlierThreshold = (relThreshold > absThreshold) ? relThreshold : absThreshold;
    for (uint32_t r = 0; r < kRounds; ++r) {
        if (result.roundAvgMs[r] > outlierThreshold) {
            result.roundIsOutlier[r] = true;
            ++result.outlierRoundsRetained;
        }
    }

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    if (enableDiagnostics) {
        if (!server.QueryMetric(1u).IsAvailable() ||
            cpuProfiler.FrameIntervalHistogram().Count() != kExpectedSamples) {
            allOpsOk = false;
        }
    }
    cpuProfiler.Reset();
    server.Reset();
#endif

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    collector.Shutdown();
    if (!memRegistry.VerifyAllBalances() || memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes != 0u) {
        allOpsOk = false;
    }
    memRegistry.Reset();
#endif

    if (result.frameHistogram.Count() != kExpectedSamples || result.frameHistogram.InvalidCount() != 0u ||
        !result.frameHistogram.P50().IsAvailable() || !result.frameHistogram.P95().IsAvailable() ||
        !result.frameHistogram.P99().IsAvailable() || !result.frameHistogram.Max().IsAvailable() ||
        !result.frameHistogram.Mean().IsAvailable()) {
        allOpsOk = false;
    }

    result.checksum = accChecksum;
    result.ok = allOpsOk;
    return result;
}

void PrintModeResult(const ModeBenchResult& r) noexcept {
    const char* name = r.modeName != nullptr ? r.modeName : "";
    const uint32_t roundCount = r.rounds <= ModeBenchResult::kMaxRounds ? r.rounds : ModeBenchResult::kMaxRounds;
    printf("BENCH_MODE profile=%s mode=%s rounds=%u frames_per_round=%u samples=%llu "
           "p50_ms=%.4f p95_ms=%.4f p99_ms=%.4f max_ms=%.4f mean_ms=%.4f "
           "outliers_retained=%u diag_self_bytes=%llu checksum=%016llx\n",
           BuildProfileName(CurrentBuildProfile()), name, roundCount, r.framesPerRound,
           static_cast<unsigned long long>(r.frameHistogram.Count()), r.frameHistogram.P50().value,
           r.frameHistogram.P95().value, r.frameHistogram.P99().value, r.frameHistogram.Max().value,
           r.frameHistogram.Mean().value, r.outlierRoundsRetained, static_cast<unsigned long long>(r.diagSelfBytes),
           static_cast<unsigned long long>(r.checksum));

    printf("BENCH_RAW_ROUNDS mode=%s", name);
    for (uint32_t i = 0; i < roundCount; ++i) {
        printf(" r%u=%.4f%s", i, r.roundAvgMs[i], r.roundIsOutlier[i] ? "*" : "");
    }
    printf("\n");
}

} // namespace

int main() {
    HostClock clock;
    HeapAllocator allocator;

#if NOVA_DIAG_IS_SHIPPING
    const ModeBenchResult ship = RunBenchMode("shipping_compiled_out", false, clock, allocator);
    PrintModeResult(ship);
    const uint64_t leaks = TotalLeaks(allocator);
    const bool ok = ship.ok && (ship.diagSelfBytes == 0u) && AllocatorClean(allocator);
    printf("NOVA_DIAG_BENCH profile=Shipping leaks=%llu ok=%d\n", static_cast<unsigned long long>(leaks),
           ok ? 1 : 0);
    return ok ? 0 : 1;
#else
    const ModeBenchResult offRes = RunBenchMode("dev_diag_off", false, clock, allocator);
    const ModeBenchResult onRes = RunBenchMode("dev_diag_on", true, clock, allocator);
    PrintModeResult(offRes);
    PrintModeResult(onRes);

    const bool checksumMatch = (offRes.checksum == onRes.checksum);
    const double deltaP95Ms = onRes.frameHistogram.P95().value - offRes.frameHistogram.P95().value;
    const uint64_t leaks = TotalLeaks(allocator);
    const bool withinSelfBudget =
            (offRes.diagSelfBytes <= kDiagnosticsSelfBudgetBytes) && (onRes.diagSelfBytes <= kDiagnosticsSelfBudgetBytes);
    const bool ok = offRes.ok && onRes.ok && checksumMatch && withinSelfBudget && AllocatorClean(allocator);

    printf("NOVA_DIAG_BENCH profile=%s workload_checksum_match=%d delta_p95_ms=%.4f "
           "diag_within_8mib=%d leaks=%llu ok=%d\n",
           BuildProfileName(CurrentBuildProfile()), checksumMatch ? 1 : 0, deltaP95Ms, withinSelfBudget ? 1 : 0,
           static_cast<unsigned long long>(leaks), ok ? 1 : 0);
    return ok ? 0 : 1;
#endif
}
