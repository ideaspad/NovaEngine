#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "accounting/memory_accounting.hpp"
#include "diagnostics.hpp"
#include "memory/allocator.hpp"
#include "sust04_common.hpp"

namespace {

using namespace nova;
using namespace nova::diag;
using namespace nova::sust04;

int g_checks = 0;
int g_failures = 0;

void Check(bool condition, const char* label) noexcept {
    ++g_checks;
    if (!condition) {
        ++g_failures;
        printf("FAIL: %s\n", label);
    }
}

struct MonotonicSimClock {
    uint64_t nowNs = UINT64_C(1000000000);
    uint64_t AdvanceNs(uint64_t deltaNs) noexcept {
        nowNs += deltaNs;
        return nowNs;
    }
};

[[maybe_unused]] uint64_t SimClockThunk(void* userData) noexcept {
    auto* clk = static_cast<MonotonicSimClock*>(userData);
    return clk->AdvanceNs(180000u); // +0.18 ms deterministic step
}

struct TrackedAlloc {
    void* ptr = nullptr;
    size_t bytes = 0;
    MemoryDomainId domain = kInvalidMemoryDomain;
    MemoryTag tag = MemoryTag::Core;
};

struct FrameCurveSample {
    uint64_t sessionId = 0;
    uint64_t worldKey = 0;
    uint64_t frameId = 0;
    uint64_t simTick = 0;
    uint64_t cpuActiveBytes = 0;
    uint64_t cpuReservedBytes = 0;
    uint64_t cpuPendingFreeBytes = 0;
    uint64_t gpuEstLiveBytes = 0;
    uint64_t diagLiveBytes = 0;
};

struct ReclaimFixture {
    uint64_t coldAssetBytes = 0;
    uint64_t pendingFenceBytes = 0;
    uint32_t pinnedSnapshots = 2;
};

ReclaimCallbackResult ReclaimColdAssets(void* userData, const ReclaimRequest& req,
                                        MemoryTagRegistry& registry) noexcept {
    auto* fix = static_cast<ReclaimFixture*>(userData);
    ReclaimCallbackResult res{};
    res.requestedReleaseBytes = fix->coldAssetBytes + fix->pendingFenceBytes;

    // Immediately free cold assets up to target.
    const uint64_t toFreeNow =
            (fix->coldAssetBytes < req.targetReleaseBytes) ? fix->coldAssetBytes : req.targetReleaseBytes;
    if (toFreeNow > 0u && registry.RecordFree(MemoryTag::Asset, toFreeNow) == ErrorCode::Ok) {
        fix->coldAssetBytes -= toFreeNow;
        res.reclaimedNowBytes = toFreeNow;
    }

    // Pending GPU fence bytes CANNOT be reclaimed immediately; mark pending fence and refuse pinned snapshots.
    if (fix->pendingFenceBytes > 0u && registry.MarkPendingFence(MemoryTag::Asset, fix->pendingFenceBytes) == ErrorCode::Ok) {
        res.pendingFenceBytes = fix->pendingFenceBytes;
    }
    res.refusedPinnedObjects = fix->pinnedSnapshots;
    res.status = ErrorCode::Ok;
    return res;
}

} // namespace

int main() {
    HeapAllocator allocator;
    MemoryAccounting accounting;
    MemoryTagRegistry memRegistry;
    MemoryPressureController pressure;
    static CpuProfiler cpuProfiler;
    static GpuTimestampCorrelator gpuCorrelator;
    static DiagnosticsServer diagServer;
    static StructuredLogger logger;
    static FailureCaptureBuffer failureCapture;

    memRegistry.Reset();
    cpuProfiler.Reset();
    cpuProfiler.SetOverflowPolicy(RingOverflowPolicy::OverwriteOldest);
    gpuCorrelator.Reset();
    diagServer.Reset();
    logger.Reset();
    failureCapture.Reset();

    const uint64_t kSessionId = UINT64_C(0x1000000078A1F31D); // > 2^53 to verify lossless dual-u32 JS/WASM round-trip
    const StringView kBuildId("nova-sust04-0.9.0-rc1");
    uint64_t digest = UINT64_C(0xCBF29CE484222325);

    // 0. Identity validation & lossless 64-bit sessionId dual-u32 split/combine.
    const SessionIdParts sidParts = SplitSessionId64(kSessionId);
    Check(CombineSessionId64(sidParts.low, sidParts.high) == kSessionId && IsValidSessionId(kSessionId) &&
                  !IsValidSessionId(0u),
          "SUST04-A lossless dual-u32 64-bit sessionId split/combine");
    char overBuild[65]{};
    memset(overBuild, 'b', 64u);
    const char nulBuild[] = {'n', 'o', 'v', '\0', '1'};
    Check(IsValidBuildId(kBuildId) && !IsValidBuildId(StringView()) && !IsValidBuildId(StringView(overBuild, 64u)) &&
                  !IsValidBuildId(StringView(nulBuild, sizeof(nulBuild))),
          "SUST04-A buildId validation rejects empty, >63B, and embedded NUL");
    CrashMarkerRecord rejectMarker{};
    Check(CrashMarkerStateMachine::TryBeginSession(rejectMarker, 0u, kBuildId) == ErrorCode::InvalidArgument &&
                  CrashMarkerStateMachine::TryBeginSession(rejectMarker, kSessionId, StringView(overBuild, 64u)) ==
                          ErrorCode::InvalidArgument &&
                  !CrashMarkerStateMachine::VerifyIntegrity(rejectMarker),
          "SUST04-A TryBeginSession rejects invalid sessionId/buildId without truncation");

    // 1. Hierarchical MemoryAccounting domains bound to the same session.
    const MemoryDomainId domRoot = accounting.CreateDomain("Root");
    const MemoryDomainId domScene = accounting.CreateDomain("Scene", domRoot);
    const MemoryDomainId domRender2D = accounting.CreateDomain("Render2D", domRoot);
    const MemoryDomainId domAsset = accounting.CreateDomain("Asset", domRoot);
    const MemoryDomainId domScript = accounting.CreateDomain("Script", domRoot);
    const MemoryDomainId domDiag = accounting.CreateDomain("Diagnostics", domRoot);
    Check(domRoot != kInvalidMemoryDomain && domScene != kInvalidMemoryDomain && domRender2D != kInvalidMemoryDomain &&
                  domAsset != kInvalidMemoryDomain && domScript != kInvalidMemoryDomain &&
                  domDiag != kInvalidMemoryDomain,
          "SUST04-A create hierarchical MemoryAccounting domains");

    // Register unified session metrics (checking Unavailable semantics before sampling).
    MetricDesc mFrameMs{101u, MetricKind::Histogram, MetricUnit::Milliseconds, "session_frame_ms", 8u};
    MetricDesc mGpuWorldMs{102u, MetricKind::Histogram, MetricUnit::Milliseconds, "gpu_world_pass_ms", 8u};
    MetricDesc mUploadBytes{103u, MetricKind::Counter, MetricUnit::Bytes, "upload_bytes", 8u};
    MetricDesc mGpuUnsupported{104u, MetricKind::Gauge, MetricUnit::Milliseconds, "gpu_legacy_query_ms", 8u};
    Check(diagServer.RegisterMetric(mFrameMs) == ErrorCode::Ok, "SUST04-A register session_frame_ms");
    Check(diagServer.RegisterMetric(mGpuWorldMs) == ErrorCode::Ok, "SUST04-A register gpu_world_pass_ms");
    Check(diagServer.RegisterMetric(mUploadBytes) == ErrorCode::Ok, "SUST04-A register upload_bytes");
    Check(diagServer.RegisterMetric(mGpuUnsupported) == ErrorCode::Ok, "SUST04-A register gpu_legacy_query_ms");
    Check(diagServer.MarkUnavailable(104u, UnavailableReason::UnsupportedBackend) == ErrorCode::Ok,
          "SUST04-A mark unsupported metric");
    const MetricValue unsampledUpload = diagServer.QueryMetric(103u);
    Check(unsampledUpload.state == MetricState::Unavailable && unsampledUpload.reason == UnavailableReason::NoSamples,
          "SUST04-A unsampled metric reports Unavailable(NoSamples) not 0");

    // 2. Bind session CrashMarker + Diagnostics DebugDraw (Development only; compiled out in Shipping).
    CrashMarkerRecord marker{};
    Check(CrashMarkerStateMachine::TryBeginSession(marker, kSessionId, kBuildId) == ErrorCode::Ok,
          "SUST04-A TryBeginSession accepts valid 64-bit sessionId + buildId");
    Check(CrashMarkerStateMachine::VerifyIntegrity(marker), "SUST04-A initial CrashMarker checksum valid");

#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    DebugDrawCollector debugDraw;
    DebugDrawBudget ddBudget{};
    ddBudget.maxLines2D = 1024;
    ddBudget.maxRects2D = 128;
    ddBudget.maxCircles2D = 64;
    ddBudget.maxMarkers2D = 64;
    Check(debugDraw.Initialize(allocator.Context(), ddBudget, &memRegistry) == ErrorCode::Ok,
          "SUST04-A initialize DebugDrawCollector in Development");
    const uint64_t diagAllocBytes = debugDraw.AllocatedBytes();
    Check(accounting.OnAllocate(domDiag, diagAllocBytes, diagAllocBytes),
          "SUST04-A mirror Diagnostics allocation into MemoryAccounting");
    Check(memRegistry.IsDiagnosticsWithinBudget(), "SUST04-A Diagnostics self-memory <= 8 MiB");
#endif

    // 3. Run 16 deterministic frames across a level switch (World 100 -> World 200 at frame 9)
    //    and a device rebuild (at frame 11), recording CPU timeline, delayed N+2 GPU readbacks,
    //    real MemoryAccounting + HeapAllocator curves, and correlated logs.
    constexpr uint32_t kTotalFrames = 16u;
    FrameCurveSample curve[kTotalFrames]{};
    TrackedAlloc liveBlocks[16]{};
    size_t liveBlockCount = 0;

    auto AllocDomainBlock = [&](MemoryDomainId dom, MemoryTag tag, size_t bytes) noexcept -> bool {
        if (liveBlockCount >= 16u) {
            return false;
        }
        void* p = allocator.Allocate(bytes, 16u);
        if (p == nullptr) {
            return false;
        }
        memset(p, 0x5A, bytes);
        if (!accounting.OnAllocate(dom, bytes, bytes) || memRegistry.RecordAlloc(tag, bytes) != ErrorCode::Ok) {
            (void)allocator.Deallocate(p, bytes, 16u);
            return false;
        }
        liveBlocks[liveBlockCount++] = TrackedAlloc{p, bytes, dom, tag};
        return true;
    };

    auto FreeLastDomainBlock = [&](bool deferred) noexcept -> bool {
        if (liveBlockCount == 0u) {
            return false;
        }
        const TrackedAlloc blk = liveBlocks[--liveBlockCount];
        if (deferred) {
            if (!accounting.OnFree(blk.domain, blk.bytes, blk.bytes, true) ||
                memRegistry.MarkPendingFence(blk.tag, blk.bytes) != ErrorCode::Ok) {
                return false;
            }
            // Complete deferred release immediately on fence completion after verifying pending state.
            const MemoryGlobalStats pendingSnap = accounting.Global();
            Check(pendingSnap.pendingFreeBytes >= blk.bytes &&
                          pendingSnap.reservedBytes == pendingSnap.activeBytes + pendingSnap.pendingFreeBytes,
                  "SUST04-A MemoryAccounting reserved == active + pendingFree");
            Check(accounting.OnPendingFreeReleased(blk.domain, blk.bytes),
                  "SUST04-A MemoryAccounting OnPendingFreeReleased");
            Check(memRegistry.OnFenceCompleted(blk.tag, blk.bytes) == ErrorCode::Ok,
                  "SUST04-A MemoryTagRegistry OnFenceCompleted");
            Check(allocator.Deallocate(blk.ptr, blk.bytes, 16u), "SUST04-A HeapAllocator free after fence");
            return true;
        }
        const bool okAcc = accounting.OnFree(blk.domain, blk.bytes, blk.bytes, false);
        const bool okReg = (memRegistry.RecordFree(blk.tag, blk.bytes) == ErrorCode::Ok);
        const bool okHeap = allocator.Deallocate(blk.ptr, blk.bytes, 16u);
        return okAcc && okReg && okHeap;
    };

    // Stagger domain peaks intentionally: Scene peaks in frames 1..6, Asset peaks in frames 7..12.
    Check(AllocDomainBlock(domScene, MemoryTag::Scene, 131072u), "SUST04-A alloc Scene 128 KiB");
    Check(AllocDomainBlock(domRender2D, MemoryTag::Render2D, 65536u), "SUST04-A alloc Render2D 64 KiB");
    Check(AllocDomainBlock(domScript, MemoryTag::Script, 32768u), "SUST04-A alloc Script 32 KiB");
    Check(memRegistry.RecordAlloc(MemoryTag::RHI_GPU_Est, 524288u) == ErrorCode::Ok,
          "SUST04-A track GPU estimate 512 KiB separately");

    MonotonicSimClock simClock{};
    uint64_t gpuCompletedAvailable = 0;
    uint64_t gpuCompletedUnavailable = 0;

    for (uint32_t f = 1u; f <= kTotalFrames; ++f) {
        const uint64_t worldKey = (f < 9u) ? 100u : 200u;
        const uint64_t simTick = static_cast<uint64_t>(f) * 20u;
        const uint64_t traceId = (kSessionId << 16u) ^ static_cast<uint64_t>(f);

        // At level transition (frame 9): free old Scene chunk before loading new Asset chunk -> staggered peaks!
        if (f == 9u) {
            Check(FreeLastDomainBlock(false), "SUST04-A free Script chunk before level switch");
            Check(FreeLastDomainBlock(true), "SUST04-A deferred-free Render2D chunk at level switch");
            Check(AllocDomainBlock(domAsset, MemoryTag::Asset, 196608u), "SUST04-A alloc level 2 Asset 192 KiB");
        }

        // CPU timeline scopes (Development records scopes; Shipping compiles macros out completely).
        {
            NOVA_PROFILE_SCOPE(cpuProfiler, "SimStep", f, 1u, &SimClockThunk, &simClock);
            NOVA_DEBUG_DRAW_BEGIN_FRAME(debugDraw, f, 0.016f);
            NOVA_DEBUG_DRAW_LINE_2D(debugDraw, Vec2(0.0f, static_cast<float>(f)), Vec2(10.0f, static_cast<float>(f)),
                                    ColorRGBA8(64, 220, 255), DebugDrawSpace::World, worldKey, 0u, 0.0f);
            NOVA_DEBUG_DRAW_END_FRAME(debugDraw);
        }
        {
            NOVA_PROFILE_SCOPE(cpuProfiler, "RenderPrep", f, 1u, &SimClockThunk, &simClock);
            Check(diagServer.Counter(103u, 4096) == ErrorCode::Ok, "SUST04-A record upload_bytes counter");
        }

        // Explicit CPU worker job with correlationId + cross-thread closure rejection check (on frame 4).
        if (f == 4u) {
            const CpuScopeToken jobTok = cpuProfiler.BeginScope("AsyncJob", f, 2u, simClock.AdvanceNs(50000u), traceId);
            Check(jobTok.active, "SUST04-A begin correlated async CPU scope");
            Check(cpuProfiler.EndScope(jobTok, 1u, simClock.AdvanceNs(20000u)) == ErrorCode::CrossContext,
                  "SUST04-A reject cross-thread CPU scope close");
            Check(cpuProfiler.EndScope(jobTok, 2u, simClock.AdvanceNs(80000u)) == ErrorCode::Ok,
                  "SUST04-A close async CPU scope on owning thread");
        }

        const double frameMs = 1.25 + static_cast<double>(f % 4u) * 0.25;
        NOVA_PROFILE_FRAME(cpuProfiler, f, frameMs);
        Check(diagServer.Sample(101u, frameMs) == ErrorCode::Ok, "SUST04-A sample session_frame_ms");

        // GPU multi-queue pass submissions (Queue 0 WorldPass + Queue 1 AsyncPostPass).
        const uint32_t qWorld = f * 10u + 1u;
        const uint32_t qPost = f * 10u + 2u;
        Check(gpuCorrelator.SubmitPass(f, qWorld, "WorldPass", 0u) == ErrorCode::Ok, "SUST04-A submit GPU WorldPass");
        Check(gpuCorrelator.SubmitPass(f, qPost, "AsyncPostPass", 1u) == ErrorCode::Ok,
              "SUST04-A submit GPU AsyncPostPass");

        // Inject device rebuild on frame 11: all in-flight pending GPU queries MUST become Unavailable(DeviceLost)!
        if (f == 11u) {
            gpuCorrelator.OnDeviceLost(f);
            Check(gpuCorrelator.PendingCount() == 0u, "SUST04-A OnDeviceLost drains pending GPU queries");
            GpuPassSample lostSample{};
            Check(gpuCorrelator.FindSampleByFrameAndQuery(11u, qWorld, lostSample) &&
                          lostSample.durationMs.state == MetricState::Unavailable &&
                          lostSample.durationMs.reason == UnavailableReason::DeviceLost,
                  "SUST04-A OnDeviceLost marks pending frame 11 WorldPass as Unavailable(DeviceLost)");
        } else if (f >= 3u && f != 12u && f != 13u) {
            // Delayed N+2 readback correlated back to submissionFrameId = f - 2.
            const uint32_t subFrame = f - 2u;
            const uint32_t subQWorld = subFrame * 10u + 1u;
            const uint32_t subQPost = subFrame * 10u + 2u;

            GpuReadbackResult rb0{};
            rb0.queryId = subQWorld;
            rb0.readbackFrameId = f;
            rb0.timestampPeriodNs = 10.0;
            rb0.tickWrapMask = UINT64_C(0xFFFFFFFF);
            // Exercise 32-bit wrap-around on frame 5 readback (subFrame 3).
            if (subFrame == 3u) {
                rb0.startTicks = UINT64_C(0xFFFFF000);
                rb0.endTicks = UINT64_C(0x00024000); // delta = 0x25000 = 151552 ticks -> 1.51552 ms
            } else {
                rb0.startTicks = 100000u;
                rb0.endTicks = 100000u + 200000u; // 2.0 ms
            }
            // Inject GpuDisjoint on subFrame 6.
            if (subFrame == 6u) {
                rb0.disjoint = true;
            }

            GpuPassSample sample0{};
            Check(gpuCorrelator.CompleteReadback(rb0, sample0) == ErrorCode::Ok,
                  "SUST04-A complete delayed N+2 WorldPass readback");
            Check(sample0.submissionFrameId == subFrame && sample0.readbackFrameId == f &&
                          sample0.readbackLatencyFrames == 2u,
                  "SUST04-A delayed GPU readback correlates to original submissionFrameId");
            if (subFrame == 6u) {
                Check(sample0.durationMs.state == MetricState::Unavailable &&
                              sample0.durationMs.reason == UnavailableReason::GpuDisjoint,
                      "SUST04-A disjoint GPU readback reports Unavailable(GpuDisjoint)");
                ++gpuCompletedUnavailable;
            } else {
                Check(sample0.durationMs.IsAvailable() && sample0.durationMs.value > 1.0,
                      "SUST04-A valid GPU readback reports Available duration");
                Check(diagServer.Sample(102u, sample0.durationMs.value) == ErrorCode::Ok,
                      "SUST04-A record GPU duration into DiagnosticsServer");
                ++gpuCompletedAvailable;
            }

            // Queue 1 AsyncPostPass: test UnsupportedBackend on subFrame 7.
            GpuReadbackResult rb1{};
            rb1.queryId = subQPost;
            rb1.readbackFrameId = f;
            rb1.timestampPeriodNs = 10.0;
            rb1.startTicks = 50000u;
            rb1.endTicks = 110000u; // 0.6 ms
            if (subFrame == 7u) {
                rb1.timestampSupported = false;
            }
            GpuPassSample sample1{};
            Check(gpuCorrelator.CompleteReadback(rb1, sample1) == ErrorCode::Ok,
                  "SUST04-A complete delayed N+2 AsyncPostPass readback");
            if (subFrame == 7u) {
                Check(sample1.durationMs.state == MetricState::Unavailable &&
                              sample1.durationMs.reason == UnavailableReason::UnsupportedBackend,
                      "SUST04-A unsupported backend GPU readback reports Unavailable(UnsupportedBackend)");
                ++gpuCompletedUnavailable;
            } else {
                Check(sample1.durationMs.IsAvailable(), "SUST04-A valid Queue 1 GPU readback Available");
                ++gpuCompletedAvailable;
            }
        }

        // Capture correlated MemoryAccounting + MemoryTagRegistry curve point for this frame.
        const MemoryGlobalStats accGlobal = accounting.Global();
        const MemoryGlobalSummary regGlobal = memRegistry.GlobalSummary();
        Check(accGlobal.reservedBytes == accGlobal.activeBytes + accGlobal.pendingFreeBytes,
              "SUST04-A per-frame MemoryAccounting reserved == active + pendingFree");
        Check(accGlobal.activeBytes == regGlobal.cpuLiveBytes,
              "SUST04-A MemoryAccounting CPU activeBytes matches MemoryTagRegistry cpuLiveBytes");
        Check(regGlobal.gpuEstLiveBytes == 524288u,
              "SUST04-A GPU estimate ledger never mixed into CPU live bytes");

        curve[f - 1u] = FrameCurveSample{
                kSessionId,
                worldKey,
                f,
                simTick,
                accGlobal.activeBytes,
                accGlobal.reservedBytes,
                accGlobal.pendingFreeBytes,
                regGlobal.gpuEstLiveBytes,
                regGlobal.diagnosticsLiveBytes,
        };
        digest = MixDigestU64(digest, worldKey);
        digest = MixDigestU64(digest, accGlobal.activeBytes);
        digest = MixDigestU64(digest, regGlobal.gpuEstLiveBytes);
    }

    // Verify staggered peaks: global simultaneous peak MUST be strictly less than sum of individual domain peaks!
    const MemoryGlobalStats finalAccGlobal = accounting.Global();
    const uint64_t sumDomainPeaks =
            accounting.Stats(domScene).peakActiveBytes + accounting.Stats(domRender2D).peakActiveBytes +
            accounting.Stats(domAsset).peakActiveBytes + accounting.Stats(domScript).peakActiveBytes +
            accounting.Stats(domDiag).peakActiveBytes;
    Check(finalAccGlobal.peakActiveBytes < sumDomainPeaks,
          "SUST04-A MemoryAccounting simultaneous global peak < sum of independent domain peaks");

    // 4. Verify Soft/Hard memory pressure reclaim semantics (requested vs reclaimedNow vs pendingFence).
    Check(pressure.Configure(MemoryBudgetConfig{1024u * 1024u, 2u * 1024u * 1024u}) == ErrorCode::Ok,
          "SUST04-A configure MemoryPressureController");
    ReclaimFixture reclaimFix{1024u * 1024u, 512u * 1024u, 2u};
    Check(memRegistry.RecordAlloc(MemoryTag::Asset, reclaimFix.coldAssetBytes + reclaimFix.pendingFenceBytes) ==
                  ErrorCode::Ok,
          "SUST04-A inject pressure asset bytes");
    Check(pressure.RegisterCallback(MemoryTag::Asset, 10, "AssetColdCache", &ReclaimColdAssets, &reclaimFix) ==
                  ErrorCode::Ok,
          "SUST04-A register reclaim callback");
    ReclaimPassSummary reclaimSum{};
    Check(pressure.EvaluateAndReclaim(memRegistry, reclaimSum) == ErrorCode::Ok, "SUST04-A evaluate and reclaim");
    Check(reclaimSum.totalRequestedReleaseBytes == 1536u * 1024u && reclaimSum.totalReclaimedNowBytes > 0u &&
                  reclaimSum.totalPendingFenceBytes == 512u * 1024u && reclaimSum.totalRefusedPinnedObjects == 2u,
          "SUST04-A reclaim distinguishes requested, reclaimedNow, pendingFence, and refusedPinned");
    // Pending fence bytes MUST still count as occupied until OnFenceCompleted.
    Check(memRegistry.OnFenceCompleted(MemoryTag::Asset, 512u * 1024u) == ErrorCode::Ok,
          "SUST04-A complete Asset pending fence");
    if (reclaimFix.coldAssetBytes > 0u) {
        Check(memRegistry.RecordFree(MemoryTag::Asset, reclaimFix.coldAssetBytes) == ErrorCode::Ok,
              "SUST04-A release remaining test cold Asset bytes");
    }

    // 5. Verify full RedactText (untruncated 1024B) + StructuredLogger pause-monotonic rate limiting
    //    + complete redaction of Cookie/URL/JWT/paths.
    {
        char fullRedacted[1024]{};
        RedactionStats fullStats{};
        const size_t fullLen = RedactText(kSensitiveCorpusMessage, fullRedacted, sizeof(fullRedacted), &fullStats);
        const StringView fullView(fullRedacted, fullLen);
        Check(VerifyZeroSecretsPresent(fullView),
              "SUST04-A full untruncated RedactText removes all Cookie/URL/JWT/path/card/chat secrets");
        Check(ContainsSubstring(fullView, "@cdn.nova.example/pak/v1.nvp?ok=1") &&
                      ContainsSubstring(fullView, "safe_tag=SUST04_SAFE_OK"),
              "SUST04-A full RedactText reaches tail and preserves safe tokens");
        Check(fullStats.Total() >= 10u, "SUST04-A full RedactText recorded >= 10 redactions");
    }

    logger.ConfigureRateLimit(RateLimitConfig{1000u, 3u});
    const LogField sensitiveFields[4] = {
            {"cookie", "sid=SUST04_COOKIE_RAW_901; theme=dark", false},
            {"authorization", "Bearer eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiJTVVNUMDRfSldUXzkwNCJ9.SUST04_JWTSIG_9040000",
             false},
            {"endpoint", "https://svc_user:SUST04_URL_CRED_903@cdn.nova.example/pak/v1.nvp?ok=1", false},
            {"local_path", "C:\\Users\\Sust04Alice\\AppData\\Local\\save.dat", false},
    };
    uint32_t pauseEmitted = 0;
    // Simulating paused frames (simTick frozen at 320, monotonic clock advances 80 ms per log, worldKey=200).
    for (uint32_t i = 0; i < 10u; ++i) {
        if (logger.Log(LogLevel::Warn, "Session", ErrorCode::DeviceLost, "ui.err.device_lost",
                       "Failed sync url=https://svc_user:SUST04_URL_CRED_903@cdn.nova.example/pak/v1.nvp?ok=1 "
                       "jwt=eyJhbGciOiJSUzI1NiJ9.eyJ1c2VyIjoiU1VTVDA0X0JBUkVfOTA1In0.SUST04_BARESIG_9050000 "
                       "path=/home/sust04_dave/.config/cred.ini",
                       Span<const LogField>(sensitiveFields, 4), 1000u + i * 80u, 16u, 320u, 200u)) {
            ++pauseEmitted;
        }
    }
    Check(pauseEmitted == 3u && logger.TotalSuppressedDuplicates() == 7u,
          "SUST04-A pause monotonic rate limit emits 3 and suppresses 7");
    // Same template at Fatal level MUST still emit immediately even while Warn is at quota!
    Check(logger.Log(LogLevel::Fatal, "Session", ErrorCode::DeviceLost, "ui.err.device_lost",
                     "Failed sync url=https://svc_user:SUST04_URL_CRED_903@cdn.nova.example/pak/v1.nvp?ok=1 "
                     "jwt=eyJhbGciOiJSUzI1NiJ9.eyJ1c2VyIjoiU1VTVDA0X0JBUkVfOTA1In0.SUST04_BARESIG_9050000 "
                     "path=/home/sust04_dave/.config/cred.ini",
                     Span<const LogField>(sensitiveFields, 4), 1800u, 16u, 320u, 200u),
          "SUST04-A Fatal with same template bypasses saturated Warn quota");
    Check(logger.Log(LogLevel::Warn, "Session", ErrorCode::DeviceLost, "ui.err.device_lost",
                     "Failed sync url=https://svc_user:SUST04_URL_CRED_903@cdn.nova.example/pak/v1.nvp?ok=1 "
                     "jwt=eyJhbGciOiJSUzI1NiJ9.eyJ1c2VyIjoiU1VTVDA0X0JBUkVfOTA1In0.SUST04_BARESIG_9050000 "
                     "path=/home/sust04_dave/.config/cred.ini",
                     Span<const LogField>(sensitiveFields, 4), 2100u, 16u, 320u, 200u),
          "SUST04-A pause monotonic window rollover re-emits");
    LogRecord lastLog{};
    Check(logger.CopyRecordAt(logger.RecordCount() - 1u, lastLog) && lastLog.suppressedSinceLastEmit == 7u &&
                  lastLog.worldKey == 200u,
          "SUST04-A rollover log reports suppressedSinceLastEmit == 7 and worldKey == 200");
    const StringView serializedLog(lastLog.serializedLine);
    Check(VerifyZeroSecretsPresent(serializedLog),
          "SUST04-A StructuredLogger serializedLine contains ZERO Cookie/URL/JWT/path/card/chat secrets");
    Check(ContainsSubstring(serializedLog, "loc=ui.err.device_lost") &&
                  ContainsSubstring(serializedLog, "frame=16 tick=320 world=200") &&
                  ContainsSubstring(serializedLog, "@cdn.nova.example/pak/v1.nvp?ok=1"),
          "SUST04-A StructuredLogger preserves localization key, frame/tick/world separation, and safe URL host");

    // 6. Verify First-Error FailureCaptureBuffer latching & full privacy redaction tied to the same session.
    FailureCaptureInput firstFault{};
    firstFault.errorCode = ErrorCode::DeviceLost;
    firstFault.signalOrExceptionCode = 11;
    firstFault.frameId = 16u;
    firstFault.simTick = 320u;
    firstFault.worldKey = 200u;
    firstFault.memoryHighWaterBytes = finalAccGlobal.peakActiveBytes;
    firstFault.diagnosticsSelfBytes = memRegistry.GlobalSummary().diagnosticsHighWaterBytes;
    firstFault.buildId = kBuildId;
    firstFault.rawMessage = kCompactSensitiveMessage;

    Check(failureCapture.CaptureSignalSafe(firstFault), "SUST04-A FailureCaptureBuffer latches first error");
    FailureCaptureInput secondFault = firstFault;
    secondFault.errorCode = ErrorCode::OutOfMemory;
    secondFault.simTick = 321u;
    Check(!failureCapture.CaptureSignalSafe(secondFault),
          "SUST04-A FailureCaptureBuffer refuses to overwrite first error");
    Check(failureCapture.FirstErrorCode() == ErrorCode::DeviceLost && failureCapture.SimTick() == 320u &&
                  failureCapture.WorldKey() == 200u && failureCapture.SubsequentAttemptCount() == 1u,
          "SUST04-A FailureCaptureBuffer preserves exact first error context");

    const StringView summary = failureCapture.SerializedSummary();
    Check(VerifyZeroSecretsPresent(summary),
          "SUST04-A FailureCaptureBuffer serialized summary contains ZERO Cookie/URL/JWT/path/card/chat secrets");
    Check(ContainsSubstring(summary, "build_id=nova-sust04-0.9.0-rc1") && ContainsSubstring(summary, "frame=16") &&
                  ContainsSubstring(summary, "tick=320") && ContainsSubstring(summary, "world=200") &&
                  ContainsSubstring(summary, "@cdn.nova.example/pak/v1.nvp?ok=1") &&
                  ContainsSubstring(summary, "safe_tag=SUST04_SAFE_OK"),
          "SUST04-A FailureCaptureBuffer preserves buildId/frame/tick/world/safe_tag (no tail truncation)");

    // Verify CrashMarker first-error binding and ConfirmedCrash cannot be masked by EndSessionCleanly.
    CrashMarkerStateMachine::MarkConfirmedCrash(marker, failureCapture.FirstErrorCode(), failureCapture.SimTick());
    CrashMarkerStateMachine::EndSessionCleanly(marker, 321u);
    Check(CrashMarkerStateMachine::VerifyIntegrity(marker), "SUST04-A CrashMarker integrity valid after crash+end");
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, PlatformExitEvidence{}) ==
                  CrashMarkerOutcome::ConfirmedCrash,
          "SUST04-A CrashMarker ConfirmedCrash takes precedence over teardown EndSessionCleanly");

    // 7. Compile-time Shipping stripping & macro argument-evaluation purity check.
    int drawEval = 0;
    int traceEval = 0;
    int debugAssertEval = 0;
    int verifyEval = 0;
    NOVA_DEBUG_DRAW(++drawEval);
    NOVA_PROFILE_FRAME(cpuProfiler, (++traceEval, 99u), 1.0);
    NOVA_DEBUG_ASSERT((++debugAssertEval, false), "debug only");
    const ErrorCode verifyRes = NOVA_VERIFY((++verifyEval, true), ErrorCode::InvalidState, "always eval");
    Check(verifyEval == 1 && verifyRes == ErrorCode::Ok, "SUST04-A NOVA_VERIFY always evaluates expression");
#if NOVA_DIAG_IS_SHIPPING
    Check(drawEval == 0 && traceEval == 0 && debugAssertEval == 0,
          "SUST04-A Shipping compiles out DebugDraw/HeavyTrace/DebugAssert with zero evaluation");
#else
    Check(drawEval == 1 && traceEval == 1 && debugAssertEval == 0,
          "SUST04-A Development evaluates DebugDraw/HeavyTrace and strips DebugAssert");
#endif

    // 8. Clean teardown of all session allocations -> strictly 0 leaks!
    while (liveBlockCount > 0u) {
        Check(FreeLastDomainBlock(false), "SUST04-A free remaining domain block");
    }
    Check(memRegistry.RecordFree(MemoryTag::RHI_GPU_Est, 524288u) == ErrorCode::Ok, "SUST04-A free GPU est");
#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    const uint64_t ddBytes = debugDraw.AllocatedBytes();
    debugDraw.Shutdown();
    Check(accounting.OnFree(domDiag, ddBytes, ddBytes, false), "SUST04-A free Diagnostics domain bytes");
#endif

    const MemoryGlobalStats endAcc = accounting.Global();
    const MemoryGlobalSummary endReg = memRegistry.GlobalSummary();
    Check(endAcc.activeBytes == 0u && endAcc.reservedBytes == 0u && endAcc.pendingFreeBytes == 0u,
          "SUST04-A MemoryAccounting zero active/reserved/pending bytes on teardown");
    Check(endReg.cpuLiveBytes == 0u && endReg.gpuEstLiveBytes == 0u && memRegistry.VerifyAllBalances(),
          "SUST04-A MemoryTagRegistry balanced and zero live bytes on teardown");

    const uint64_t heapLeaks = allocator.ActiveCount() + allocator.ActiveBytes() +
                               allocator.InvalidDeallocationCount() + allocator.CrossContextDeallocationCount();
    Check(heapLeaks == 0u, "SUST04-A HeapAllocator zero leaks");

    digest = MixDigestView(digest, summary);
    digest = MixDigestU64(digest, gpuCompletedAvailable);
    digest = MixDigestU64(digest, gpuCompletedUnavailable);
    digest = MixDigestU64(digest, static_cast<uint64_t>(failureCapture.FirstErrorCode()));

    printf("SUST04_SESSION profile=%s session_id=%llu build_id=nova-sust04-0.9.0-rc1 frames=%u "
           "cpu_scopes=%zu gpu_avail=%llu gpu_unavail=%llu mem_global_peak=%llu mem_sum_peaks=%llu "
           "redacted_total=%u draw_eval=%d trace_eval=%d debug_assert_eval=%d verify_eval=%d "
           "checks=%d failures=%d leaks=%llu digest=%016llx\n",
           BuildProfileName(CurrentBuildProfile()), static_cast<unsigned long long>(kSessionId), kTotalFrames,
           cpuProfiler.ScopeCount(), static_cast<unsigned long long>(gpuCompletedAvailable),
           static_cast<unsigned long long>(gpuCompletedUnavailable),
           static_cast<unsigned long long>(finalAccGlobal.peakActiveBytes),
           static_cast<unsigned long long>(sumDomainPeaks),
           failureCapture.LastRedactionStats().Total() + logger.CumulativeRedactions().Total(), drawEval, traceEval,
           debugAssertEval, verifyEval, g_checks, g_failures, static_cast<unsigned long long>(heapLeaks),
           static_cast<unsigned long long>(digest));
    return (g_failures == 0 && heapLeaks == 0u) ? 0 : 1;
}
