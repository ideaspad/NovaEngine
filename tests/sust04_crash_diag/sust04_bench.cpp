#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "accounting/memory_accounting.hpp"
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
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return static_cast<uint64_t>(ts.tv_sec) * UINT64_C(1000000000) + static_cast<uint64_t>(ts.tv_nsec);
    }
};

[[maybe_unused]] uint64_t HostClockThunk(void* userData) noexcept {
    return static_cast<const HostClock*>(userData)->NowNs();
}

// Identical deterministic gameplay simulation workload across Dev ON / Dev OFF / Shipping modes.
uint64_t RunDeterministicGameplayFrame(uint64_t frameIndex, uint32_t entityCount) noexcept {
    Pcg32 rng(UINT64_C(0x5355535430344245) ^ (frameIndex * UINT64_C(0x9E3779B97F4A7C15)), UINT64_C(7));
    uint64_t acc = UINT64_C(0xCBF29CE484222325);
    for (uint32_t i = 0; i < entityCount; ++i) {
        const uint32_t v = rng.NextU32();
        acc = (acc * UINT64_C(1099511628211)) ^ static_cast<uint64_t>(v);
    }
    return acc;
}

void SortDoubles(double* values, size_t count) noexcept {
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

double PercentileFromSorted(const double* sorted, size_t count, double pct) noexcept {
    if (count == 0u) {
        return 0.0;
    }
    const double rankFloat = ceil((pct / 100.0) * static_cast<double>(count));
    size_t idx = (rankFloat < 1.0) ? 0u : static_cast<size_t>(rankFloat - 1.0);
    if (idx >= count) {
        idx = count - 1u;
    }
    return sorted[idx];
}

constexpr uint32_t kRounds = 16u;
constexpr uint32_t kFramesPerRound = 20u;
constexpr uint32_t kTotalFrames = kRounds * kFramesPerRound;
constexpr uint32_t kDebugLinesPerFrame = 4096u;
constexpr uint32_t kEntitiesPerFrame = 1024u;

struct BenchResult {
    const char* modeName = "";
    uint64_t checksum = 0;
    uint64_t diagSelfBytes = 0;
    uint64_t memPeakBytes = 0;
    double minUs = 0.0;
    double p50Us = 0.0;
    double p95Us = 0.0;
    double p99Us = 0.0;
    double meanUs = 0.0;
    double maxUs = 0.0;
    uint32_t outlierRoundsRetained = 0;
    double roundAvgUs[kRounds]{};
    bool roundIsOutlier[kRounds]{};
    double rawFrameUs[kTotalFrames]{};
};

BenchResult RunBenchMode(const char* modeName, bool enableDevDiag, bool enableRetainedShipDiag, HostClock& clock,
                         HeapAllocator& allocator) noexcept {
    BenchResult out{};
    out.modeName = modeName;

    static MemoryAccounting accounting;
    static MemoryTagRegistry memRegistry;
    static CpuProfiler cpuProfiler;
    static GpuTimestampCorrelator gpuCorrelator;
    static DiagnosticsServer server;
    static StructuredLogger logger;

    accounting = MemoryAccounting{};
    const MemoryDomainId domRoot = accounting.CreateDomain("Root");
    const MemoryDomainId domScene = accounting.CreateDomain("Scene", domRoot);
    const MemoryDomainId domDiag = accounting.CreateDomain("Diagnostics", domRoot);

    memRegistry.Reset();
    cpuProfiler.Reset();
    cpuProfiler.SetEnabled(enableDevDiag);
    cpuProfiler.SetOverflowPolicy(RingOverflowPolicy::OverwriteOldest);
    gpuCorrelator.Reset();
    server.Reset();
    logger.Reset();
    logger.ConfigureRateLimit(RateLimitConfig{1000u, 3u});

    MetricDesc mFrame{1u, MetricKind::Counter, MetricUnit::Count, "frame_count", 8u};
    MetricDesc mLines{2u, MetricKind::Counter, MetricUnit::Count, "debug_lines", 8u};
    (void)server.RegisterMetric(mFrame);
    (void)server.RegisterMetric(mLines);

    CrashMarkerRecord marker{};
    if (enableDevDiag || enableRetainedShipDiag) {
        CrashMarkerStateMachine::BeginSession(marker, UINT64_C(9001), "nova-sust04-bench");
    }

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    DebugDrawCollector collector;
    DebugDrawBudget budget{};
    budget.maxLines2D = kDebugLinesPerFrame;
    budget.maxRects2D = 128;
    budget.maxCircles2D = 64;
    budget.maxMarkers2D = 64;
    (void)collector.Initialize(allocator.Context(), budget, &memRegistry);
    collector.SetEnabled(enableDevDiag);
    out.diagSelfBytes = collector.AllocatedBytes();
    (void)accounting.OnAllocate(domDiag, out.diagSelfBytes, out.diagSelfBytes);
#else
    (void)allocator;
    (void)domDiag;
    out.diagSelfBytes = 0u;
#endif

    uint64_t globalFrame = 0;
    uint64_t accChecksum = 0;
    double sumUs = 0.0;

    for (uint32_t r = 0; r < kRounds; ++r) {
        double roundSumUs = 0.0;
        for (uint32_t f = 0; f < kFramesPerRound; ++f) {
            ++globalFrame;
            const uint64_t t0 = clock.NowNs();

            {
                NOVA_PROFILE_SCOPE(cpuProfiler, "SimFrame", globalFrame, 1u, &HostClockThunk, &clock);
                accChecksum ^= RunDeterministicGameplayFrame(globalFrame, kEntitiesPerFrame);
            }

            {
                NOVA_PROFILE_SCOPE(cpuProfiler, "DebugDraw", globalFrame, 1u, &HostClockThunk, &clock);
                NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, globalFrame, 0.016f);
                for (uint32_t i = 0; i < kDebugLinesPerFrame; ++i) {
                    NOVA_DEBUG_DRAW_LINE_2D(collector, Vec2(static_cast<float>(i) * 0.25f, 0.0f),
                                            Vec2(static_cast<float>(i) * 0.25f + 1.0f, 8.0f), ColorRGBA8(64, 200, 255),
                                            DebugDrawSpace::World, 1u, 0u, 0.0f);
                }
                NOVA_DEBUG_DRAW_END_FRAME(collector);
            }

            if (enableDevDiag) {
                (void)accounting.OnAllocate(domScene, 1024u, 1024u);
                (void)memRegistry.RecordAlloc(MemoryTag::Scene, 1024u);
                (void)gpuCorrelator.SubmitPass(globalFrame, static_cast<uint32_t>(globalFrame), "MainPass", 0u);
                if (globalFrame >= 3u) {
                    GpuReadbackResult rb{};
                    rb.queryId = static_cast<uint32_t>(globalFrame - 2u);
                    rb.readbackFrameId = globalFrame;
                    rb.startTicks = 1000u;
                    rb.endTicks = 150000u;
                    rb.timestampPeriodNs = 10.0;
                    GpuPassSample gs{};
                    (void)gpuCorrelator.CompleteReadback(rb, gs);
                }
                (void)server.Counter(1u, 1);
                (void)server.Counter(2u, static_cast<int64_t>(kDebugLinesPerFrame));
                (void)accounting.OnFree(domScene, 1024u, 1024u, false);
                (void)memRegistry.RecordFree(MemoryTag::Scene, 1024u);
            } else if (enableRetainedShipDiag) {
                // Shipping retained low-cost path: base counter + rate-limited redacted log + crash marker tick.
                (void)server.Counter(1u, 1);
                (void)logger.Log(LogLevel::Info, "Frame", ErrorCode::Ok, "loc.frame.ok", "tick ok",
                                 Span<const LogField>{}, t0 / UINT64_C(1000000), globalFrame, globalFrame, 1u);
                marker.lastTick = globalFrame;
            }

            const uint64_t t1 = clock.NowNs();
            const double frameUs = static_cast<double>(t1 >= t0 ? (t1 - t0) : 0u) / 1000.0;
            NOVA_PROFILE_FRAME(cpuProfiler, globalFrame, frameUs / 1000.0);

            out.rawFrameUs[globalFrame - 1u] = frameUs;
            sumUs += frameUs;
            roundSumUs += frameUs;
        }
        out.roundAvgUs[r] = roundSumUs / static_cast<double>(kFramesPerRound);
    }

    if (enableDevDiag || enableRetainedShipDiag) {
        CrashMarkerStateMachine::EndSessionCleanly(marker, globalFrame);
    }

    out.memPeakBytes = accounting.Global().peakActiveBytes;

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    const uint64_t ddBytes = collector.AllocatedBytes();
    collector.Shutdown();
    (void)accounting.OnFree(domDiag, ddBytes, ddBytes, false);
#endif

    // Compute exact percentiles from ALL raw frame samples (ZERO samples discarded!).
    double sortedFrames[kTotalFrames]{};
    memcpy(sortedFrames, out.rawFrameUs, sizeof(sortedFrames));
    SortDoubles(sortedFrames, kTotalFrames);
    out.minUs = sortedFrames[0];
    out.p50Us = PercentileFromSorted(sortedFrames, kTotalFrames, 50.0);
    out.p95Us = PercentileFromSorted(sortedFrames, kTotalFrames, 95.0);
    out.p99Us = PercentileFromSorted(sortedFrames, kTotalFrames, 99.0);
    out.maxUs = sortedFrames[kTotalFrames - 1u];
    out.meanUs = sumUs / static_cast<double>(kTotalFrames);

    // Flag jitter/outlier rounds with '*' WITHOUT deleting them from raw samples!
    double sortedRounds[kRounds]{};
    memcpy(sortedRounds, out.roundAvgUs, sizeof(sortedRounds));
    SortDoubles(sortedRounds, kRounds);
    const double medianRoundUs = sortedRounds[kRounds / 2u];
    const double relThresh = medianRoundUs * 1.25;
    const double absThresh = medianRoundUs + 15.0;
    const double outlierThresh = (relThresh > absThresh) ? relThresh : absThresh;
    for (uint32_t r = 0; r < kRounds; ++r) {
        if (out.roundAvgUs[r] > outlierThresh) {
            out.roundIsOutlier[r] = true;
            ++out.outlierRoundsRetained;
        }
    }

    out.checksum = accChecksum;
    return out;
}

void PrintResult(const BenchResult& r) noexcept {
    printf("BENCH_MODE profile=%s mode=%s rounds=%u frames_per_round=%u samples=%u "
           "min_us=%.3f p50_us=%.3f p95_us=%.3f p99_us=%.3f mean_us=%.3f max_us=%.3f "
           "outliers_retained=%u diag_self_bytes=%llu mem_peak_bytes=%llu checksum=%016llx\n",
           BuildProfileName(CurrentBuildProfile()), r.modeName, kRounds, kFramesPerRound, kTotalFrames, r.minUs,
           r.p50Us, r.p95Us, r.p99Us, r.meanUs, r.maxUs, r.outlierRoundsRetained,
           static_cast<unsigned long long>(r.diagSelfBytes), static_cast<unsigned long long>(r.memPeakBytes),
           static_cast<unsigned long long>(r.checksum));

    printf("BENCH_RAW_ROUNDS mode=%s", r.modeName);
    for (uint32_t i = 0; i < kRounds; ++i) {
        printf(" r%u=%.3f%s", i, r.roundAvgUs[i], r.roundIsOutlier[i] ? "*" : "");
    }
    printf("\n");
}

} // namespace

int main() {
    HostClock clock;
    HeapAllocator allocator;

    int drawEval = 0;
    int traceEval = 0;
    int debugAssertEval = 0;
    int verifyEval = 0;
    static CpuProfiler dummyProf;
    NOVA_DEBUG_DRAW(++drawEval);
    NOVA_PROFILE_FRAME(dummyProf, (++traceEval, 1u), 1.0);
    NOVA_DEBUG_ASSERT((++debugAssertEval, false), "debug only");
    (void)NOVA_VERIFY((++verifyEval, true), ErrorCode::InvalidState, "verify");

#if NOVA_DIAG_IS_SHIPPING
    const BenchResult shipBase = RunBenchMode("shipping_compiled_out", false, false, clock, allocator);
    const BenchResult shipRetained = RunBenchMode("shipping_retained_diag", false, true, clock, allocator);
    PrintResult(shipBase);
    PrintResult(shipRetained);

    const bool checksumMatch = (shipBase.checksum == shipRetained.checksum);
    const double deltaP95Us = shipRetained.p95Us - shipBase.p95Us;
    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes();
    const bool purityOk = (drawEval == 0 && traceEval == 0 && debugAssertEval == 0 && verifyEval == 1);
    const bool ok = checksumMatch && purityOk && (leaks == 0u);

    printf("SUST04_BENCH profile=Shipping workload_checksum_match=%d retained_delta_p95_us=%.3f "
           "draw_eval=%d trace_eval=%d debug_assert_eval=%d verify_eval=%d leaks=%llu ok=%d\n",
           checksumMatch ? 1 : 0, deltaP95Us, drawEval, traceEval, debugAssertEval, verifyEval,
           static_cast<unsigned long long>(leaks), ok ? 1 : 0);
    return ok ? 0 : 1;
#else
    const BenchResult devOff = RunBenchMode("dev_diag_off", false, false, clock, allocator);
    const BenchResult devOn = RunBenchMode("dev_diag_on", true, false, clock, allocator);
    PrintResult(devOff);
    PrintResult(devOn);

    const bool checksumMatch = (devOff.checksum == devOn.checksum);
    const double deltaP95Us = devOn.p95Us - devOff.p95Us;
    const bool withinSelfBudget = (devOn.diagSelfBytes <= kDiagnosticsSelfBudgetBytes);
    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes();
    const bool ok = checksumMatch && withinSelfBudget && (leaks == 0u);

    printf("SUST04_BENCH profile=%s workload_checksum_match=%d dev_delta_p95_us=%.3f "
           "diag_within_8mib=%d draw_eval=%d trace_eval=%d debug_assert_eval=%d verify_eval=%d leaks=%llu ok=%d\n",
           BuildProfileName(CurrentBuildProfile()), checksumMatch ? 1 : 0, deltaP95Us, withinSelfBudget ? 1 : 0,
           drawEval, traceEval, debugAssertEval, verifyEval, static_cast<unsigned long long>(leaks), ok ? 1 : 0);
    return ok ? 0 : 1;
#endif
}
