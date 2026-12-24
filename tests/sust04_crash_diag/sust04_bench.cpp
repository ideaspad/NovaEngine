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
    static constexpr uint64_t kNsPerSec = UINT64_C(1000000000);
    uint64_t freq = kNsPerSec;
    mutable uint64_t lastNs = 0u;

    HostClock() noexcept = default;

    [[nodiscard]] uint64_t NowNs() const noexcept {
        struct timespec ts{};
#if defined(_MSC_VER)
        const bool ok = (timespec_get(&ts, TIME_UTC) == TIME_UTC);
#else
        const bool ok = (clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
#endif
        if (!ok || ts.tv_sec < 0 || ts.tv_nsec < 0) {
            return lastNs;
        }
        const uint64_t sec = static_cast<uint64_t>(ts.tv_sec);
        const uint64_t nsec = static_cast<uint64_t>(ts.tv_nsec);
        if (sec > (UINT64_MAX - nsec) / kNsPerSec) {
            lastNs = UINT64_MAX;
            return lastNs;
        }
        const uint64_t cur = sec * kNsPerSec + nsec;
        if (cur >= lastNs) {
            lastNs = cur;
        }
        return lastNs;
    }
};

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
uint64_t HostClockThunk(void* userData) noexcept {
    if (userData == nullptr) {
        return 0u;
    }
    return static_cast<const HostClock*>(userData)->NowNs();
}
#endif

// Identical deterministic gameplay simulation workload across Dev ON / Dev OFF / Shipping modes.
uint64_t RunDeterministicGameplayFrame(uint64_t frameIndex, uint32_t entityCount) noexcept {
    Pcg32 rng(UINT64_C(0x5355535430344245) ^ (frameIndex * UINT64_C(0x9E3779B97F4A7C15)), UINT64_C(7));
    uint64_t acc = UINT64_C(0xCBF29CE484222325);
    for (uint32_t i = 0u; i < entityCount; ++i) {
        const uint32_t v = rng.NextU32();
        acc = (acc * UINT64_C(1099511628211)) ^ static_cast<uint64_t>(v);
    }
    return acc;
}

void SortDoubles(double* values, size_t count) noexcept {
    if (values == nullptr || count < 2u) {
        return;
    }
    for (size_t i = 1u; i < count; ++i) {
        const double key = values[i];
        size_t j = i;
        while (j > 0u && values[j - 1u] > key) {
            values[j] = values[j - 1u];
            --j;
        }
        values[j] = key;
    }
}

[[nodiscard]] double PercentileFromSorted(const double* sorted, size_t count, double pct) noexcept {
    if (sorted == nullptr || count == 0u || !isfinite(pct)) {
        return 0.0;
    }
    const double clamped = (pct < 0.0) ? 0.0 : (pct > 100.0 ? 100.0 : pct);
    const double rankFloat = ceil((clamped / 100.0) * static_cast<double>(count));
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

static_assert(kRounds > 0u && kFramesPerRound > 0u && kTotalFrames == kRounds * kFramesPerRound,
              "Benchmark round/frame dimensions must be positive and bounded");

struct BenchResult {
    const char* modeName = "";
    bool healthy = true;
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
    out.modeName = (modeName != nullptr) ? modeName : "";

    static MemoryAccounting accounting;
    static MemoryTagRegistry memRegistry;
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    static CpuProfiler cpuProfiler;
    static GpuTimestampCorrelator gpuCorrelator;
#endif
    static DiagnosticsServer server;
    static StructuredLogger logger;

    accounting = MemoryAccounting{};
    const MemoryDomainId domRoot = accounting.CreateDomain("Root");
    const MemoryDomainId domScene = accounting.CreateDomain("Scene", domRoot);
    const MemoryDomainId domDiag = accounting.CreateDomain("Diagnostics", domRoot);
    if (domRoot == kInvalidMemoryDomain || domScene == kInvalidMemoryDomain || domDiag == kInvalidMemoryDomain) {
        out.healthy = false;
    }

    memRegistry.Reset();
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    cpuProfiler.Reset();
    cpuProfiler.SetEnabled(enableDevDiag);
    cpuProfiler.SetOverflowPolicy(RingOverflowPolicy::OverwriteOldest);
    gpuCorrelator.Reset();
#endif
    server.Reset();
    logger.Reset();
    logger.ConfigureRateLimit(RateLimitConfig{1000u, 3u});

    MetricDesc mFrame{1u, MetricKind::Counter, MetricUnit::Count, "frame_count", 8u};
    MetricDesc mLines{2u, MetricKind::Counter, MetricUnit::Count, "debug_lines", 8u};
    if (server.RegisterMetric(mFrame) != ErrorCode::Ok || server.RegisterMetric(mLines) != ErrorCode::Ok) {
        out.healthy = false;
    }

    CrashMarkerRecord marker{};
    if (enableDevDiag || enableRetainedShipDiag) {
        if (CrashMarkerStateMachine::TryBeginSession(marker, UINT64_C(9001), "nova-sust04-bench") != ErrorCode::Ok) {
            out.healthy = false;
        }
    }

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    DebugDrawCollector collector;
    DebugDrawBudget budget{};
    budget.maxLines2D = kDebugLinesPerFrame;
    budget.maxRects2D = 128;
    budget.maxCircles2D = 64;
    budget.maxMarkers2D = 64;
    if (collector.Initialize(allocator.Context(), budget, &memRegistry) != ErrorCode::Ok) {
        out.healthy = false;
    }
    collector.SetEnabled(enableDevDiag);
    out.diagSelfBytes = collector.AllocatedBytes();
    if (out.diagSelfBytes > 0u && !accounting.OnAllocate(domDiag, out.diagSelfBytes, out.diagSelfBytes)) {
        out.healthy = false;
    }
#else
    (void)allocator;
    out.diagSelfBytes = 0u;
#endif

    uint64_t globalFrame = 0u;
    uint64_t accChecksum = 0u;
    double sumUs = 0.0;

    for (uint32_t r = 0u; r < kRounds; ++r) {
        double roundSumUs = 0.0;
        for (uint32_t f = 0u; f < kFramesPerRound; ++f) {
            ++globalFrame;
            const uint64_t t0 = clock.NowNs();

            {
                NOVA_PROFILE_SCOPE(cpuProfiler, "SimFrame", globalFrame, 1u, &HostClockThunk, &clock);
                accChecksum ^= RunDeterministicGameplayFrame(globalFrame, kEntitiesPerFrame);
            }

            {
                NOVA_PROFILE_SCOPE(cpuProfiler, "DebugDraw", globalFrame, 1u, &HostClockThunk, &clock);
                NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, globalFrame, 0.016f);
                for (uint32_t i = 0u; i < kDebugLinesPerFrame; ++i) {
                    NOVA_DEBUG_DRAW_LINE_2D(collector, Vec2(static_cast<float>(i) * 0.25f, 0.0f),
                                            Vec2(static_cast<float>(i) * 0.25f + 1.0f, 8.0f), ColorRGBA8(64, 200, 255),
                                            DebugDrawSpace::World, 1u, 0u, 0.0f);
                }
                NOVA_DEBUG_DRAW_END_FRAME(collector);
            }

            if (enableDevDiag) {
                if (!accounting.OnAllocate(domScene, 1024u, 1024u) ||
                    memRegistry.RecordAlloc(MemoryTag::Scene, 1024u) != ErrorCode::Ok) {
                    out.healthy = false;
                }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
                if (gpuCorrelator.SubmitPass(globalFrame, static_cast<uint32_t>(globalFrame), "MainPass", 0u) !=
                    ErrorCode::Ok) {
                    out.healthy = false;
                }
                if (globalFrame >= 3u) {
                    GpuReadbackResult rb{};
                    rb.queryId = static_cast<uint32_t>(globalFrame - 2u);
                    rb.readbackFrameId = globalFrame;
                    rb.startTicks = 1000u;
                    rb.endTicks = 150000u;
                    rb.timestampPeriodNs = 10.0;
                    GpuPassSample gs{};
                    if (gpuCorrelator.CompleteReadback(rb, gs) != ErrorCode::Ok) {
                        out.healthy = false;
                    }
                }
#endif
                if (server.Counter(1u, 1) != ErrorCode::Ok ||
                    server.Counter(2u, static_cast<int64_t>(kDebugLinesPerFrame)) != ErrorCode::Ok) {
                    out.healthy = false;
                }
                if (!accounting.OnFree(domScene, 1024u, 1024u, false) ||
                    memRegistry.RecordFree(MemoryTag::Scene, 1024u) != ErrorCode::Ok) {
                    out.healthy = false;
                }
            } else if (enableRetainedShipDiag) {
                // Shipping retained low-cost path: base counter + rate-limited redacted log + crash marker tick.
                if (server.Counter(1u, 1) != ErrorCode::Ok) {
                    out.healthy = false;
                }
                (void)logger.Log(LogLevel::Info, "Frame", ErrorCode::Ok, "loc.frame.ok", "tick ok",
                                 Span<const LogField>{}, t0 / UINT64_C(1000000), globalFrame, globalFrame, 1u);
                marker.lastTick = globalFrame;
                marker.checksum = CrashMarkerStateMachine::ComputeChecksum(marker);
            }

            const uint64_t t1 = clock.NowNs();
            const double frameUs = static_cast<double>(t1 >= t0 ? (t1 - t0) : 0u) / 1000.0;
            NOVA_PROFILE_FRAME(cpuProfiler, globalFrame, frameUs / 1000.0);

            if (globalFrame >= 1u && globalFrame <= kTotalFrames) {
                out.rawFrameUs[globalFrame - 1u] = frameUs;
            } else {
                out.healthy = false;
            }
            sumUs += frameUs;
            roundSumUs += frameUs;
        }
        out.roundAvgUs[r] = roundSumUs / static_cast<double>(kFramesPerRound);
    }

    if (enableDevDiag || enableRetainedShipDiag) {
        CrashMarkerStateMachine::EndSessionCleanly(marker, globalFrame);
        if (!CrashMarkerStateMachine::VerifyIntegrity(marker) ||
            CrashMarkerStateMachine::ClassifyResidualMarker(marker, PlatformExitEvidence{}) !=
                    CrashMarkerOutcome::CleanSession) {
            out.healthy = false;
        }
    }

    out.memPeakBytes = accounting.Global().peakActiveBytes;

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    const uint64_t ddBytes = collector.AllocatedBytes();
    collector.Shutdown();
    if (ddBytes > 0u && !accounting.OnFree(domDiag, ddBytes, ddBytes, false)) {
        out.healthy = false;
    }
#endif

    const MemoryGlobalStats endAcc = accounting.Global();
    const MemoryGlobalSummary endReg = memRegistry.GlobalSummary();
    if (endAcc.activeBytes != 0u || endAcc.reservedBytes != 0u || endAcc.pendingFreeBytes != 0u ||
        endReg.cpuLiveBytes != 0u || endReg.gpuEstLiveBytes != 0u || !memRegistry.VerifyAllBalances()) {
        out.healthy = false;
    }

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
    for (uint32_t r = 0u; r < kRounds; ++r) {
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
    for (uint32_t i = 0u; i < kRounds; ++i) {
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
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    static CpuProfiler dummyProf;
#endif
    NOVA_DEBUG_DRAW(++drawEval);
    NOVA_PROFILE_FRAME(dummyProf, (++traceEval, 1u), 1.0);
#if NOVA_DIAG_IS_SHIPPING
    NOVA_PROFILE_SCOPE(dummyProf, (++traceEval, "ship_scope"), (++traceEval, 1u), 1u, nullptr, nullptr);
    NOVA_DEBUG_DRAW_LINE_2D(dummyCollector, Vec2(static_cast<float>(++drawEval), 0.0f), Vec2(1.0f, 1.0f),
                            ColorRGBA8(0, 0, 0), DebugDrawSpace::World, 0u, 0u, 0.0f);
#endif
    NOVA_DEBUG_ASSERT((++debugAssertEval, false), "debug only");
    const ErrorCode verifyStatus = NOVA_VERIFY((++verifyEval, true), ErrorCode::InvalidState, "verify");

#if NOVA_DIAG_IS_SHIPPING
    const BenchResult shipBase = RunBenchMode("shipping_compiled_out", false, false, clock, allocator);
    const BenchResult shipRetained = RunBenchMode("shipping_retained_diag", false, true, clock, allocator);
    PrintResult(shipBase);
    PrintResult(shipRetained);

    const bool checksumMatch = (shipBase.checksum == shipRetained.checksum);
    const double deltaP95Us = shipRetained.p95Us - shipBase.p95Us;
    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes() + allocator.InvalidDeallocationCount() +
                           allocator.CrossContextDeallocationCount();
    const bool purityOk = (drawEval == 0 && traceEval == 0 && debugAssertEval == 0 && verifyEval == 1 &&
                           verifyStatus == ErrorCode::Ok);
    const bool ok = shipBase.healthy && shipRetained.healthy && checksumMatch && purityOk && (leaks == 0u);

    printf("SUST04_BENCH profile=Shipping workload_checksum_match=%d retained_delta_p95_us=%.3f "
           "draw_eval=%d trace_eval=%d debug_assert_eval=%d verify_eval=%d leaks=%llu ok=%d\n",
           checksumMatch ? 1 : 0, deltaP95Us, drawEval, traceEval, debugAssertEval, verifyEval,
           static_cast<unsigned long long>(leaks), ok ? 1 : 0);
    fflush(stdout);
    return ok ? 0 : 1;
#else
    const BenchResult devOff = RunBenchMode("dev_diag_off", false, false, clock, allocator);
    const BenchResult devOn = RunBenchMode("dev_diag_on", true, false, clock, allocator);
    PrintResult(devOff);
    PrintResult(devOn);

    const bool checksumMatch = (devOff.checksum == devOn.checksum);
    const double deltaP95Us = devOn.p95Us - devOff.p95Us;
    const bool withinSelfBudget = (devOn.diagSelfBytes <= kDiagnosticsSelfBudgetBytes);
    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes() + allocator.InvalidDeallocationCount() +
                           allocator.CrossContextDeallocationCount();
    const bool purityOk = (drawEval == 1 && traceEval == 1 && debugAssertEval == 0 && verifyEval == 1 &&
                           verifyStatus == ErrorCode::Ok);
    const bool ok = devOff.healthy && devOn.healthy && checksumMatch && withinSelfBudget && purityOk && (leaks == 0u);

    printf("SUST04_BENCH profile=%s workload_checksum_match=%d dev_delta_p95_us=%.3f "
           "diag_within_8mib=%d draw_eval=%d trace_eval=%d debug_assert_eval=%d verify_eval=%d leaks=%llu ok=%d\n",
           BuildProfileName(CurrentBuildProfile()), checksumMatch ? 1 : 0, deltaP95Us, withinSelfBudget ? 1 : 0,
           drawEval, traceEval, debugAssertEval, verifyEval, static_cast<unsigned long long>(leaks), ok ? 1 : 0);
    fflush(stdout);
    return ok ? 0 : 1;
#endif
}
