#include <math.h>
#include <stdio.h>
#include <string.h>
#include <type_traits>

#include "diagnostics.hpp"
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
#include "accounting/host_memory_trim.hpp"
#include "accounting/memory_residency.hpp"
#endif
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

struct CapturedAssertRecord {
    uint32_t count = 0;
    AssertEvent last{};
    bool reenterResetHandler = false;
};

AssertAction TestAssertHandler(void* userData, const AssertEvent& event) noexcept {
    CapturedAssertRecord* rec = static_cast<CapturedAssertRecord*>(userData);
    ++rec->count;
    rec->last = event;
    if (rec->reenterResetHandler) {
        rec->reenterResetHandler = false;
        SetAssertHandler(nullptr, nullptr);
    }
#if NOVA_DIAG_IS_DEBUG
    return AssertAction::Break;
#elif NOVA_DIAG_IS_SHIPPING
    return AssertAction::Degrade;
#else
    return AssertAction::Continue;
#endif
}

[[maybe_unused]] uint64_t StepClockNs(void* userData) noexcept {
    uint64_t* t = static_cast<uint64_t*>(userData);
    const uint64_t current = *t;
    *t += 250000u; // +0.25 ms per call
    return current;
}

void TestDiag01ProfileAndAssertions() {
    ResetAssertStats();
    CapturedAssertRecord captured{};
    SetAssertHandler(&TestAssertHandler, &captured);

#if NOVA_DIAG_IS_DEBUG
    Check(CurrentBuildProfile() == BuildProfile::Debug, "DIAG-01 profile Debug");
    Check(NOVA_DIAG_ENABLE_DEBUG_DRAW == 1, "DIAG-01 debug draw enabled in Debug");
#elif NOVA_DIAG_IS_DEVELOPMENT
    Check(CurrentBuildProfile() == BuildProfile::Development, "DIAG-01 profile Development");
    Check(NOVA_DIAG_ENABLE_DEBUG_DRAW == 1, "DIAG-01 debug draw enabled in Development");
#else
    Check(CurrentBuildProfile() == BuildProfile::Shipping, "DIAG-01 profile Shipping");
    Check(NOVA_DIAG_ENABLE_DEBUG_DRAW == 0, "DIAG-01 debug draw disabled in Shipping");
#endif

    int debugEval = 0;
    NOVA_DEBUG_ASSERT((++debugEval, false), "debug invariant");
#if NOVA_DIAG_IS_DEBUG
    Check(debugEval == 1, "DIAG-01 Debug evaluates NOVA_DEBUG_ASSERT");
    Check(GetAssertStats().debugAssertFailures == 1, "DIAG-01 Debug records debug assert failure");
    Check(GetAssertStats().breakRequests == 1, "DIAG-01 Debug requests break");
    Check(!captured.last.redacted && captured.last.expression != nullptr, "DIAG-01 Debug keeps expr");
#else
    Check(debugEval == 0, "DIAG-01 Development/Shipping strips NOVA_DEBUG_ASSERT without eval");
    Check(GetAssertStats().debugAssertFailures == 0, "DIAG-01 Development/Shipping zero debug assert failures");
#endif

    NOVA_ASSERT(false, "logic invariant");
    Check(GetAssertStats().assertFailures == 1, "DIAG-01 NOVA_ASSERT failure recorded");
#if NOVA_DIAG_IS_SHIPPING
    Check(captured.last.redacted, "DIAG-01 Shipping redacts NOVA_ASSERT metadata");
    Check(captured.last.expression == nullptr && captured.last.file == nullptr,
          "DIAG-01 Shipping strips expr/file strings");
    Check(GetAssertStats().degradeEvents >= 1, "DIAG-01 Shipping triggers controlled degrade");
#else
    Check(!captured.last.redacted && captured.last.expression != nullptr && captured.last.file != nullptr,
          "DIAG-01 Debug/Development keeps NOVA_ASSERT metadata");
#endif

    int verifySideEffects = 0;
    const ErrorCode okCode = NOVA_VERIFY((++verifySideEffects, true), ErrorCode::InvalidState, "ok verify");
    const ErrorCode failCode = NOVA_VERIFY((++verifySideEffects, false), ErrorCode::InvalidState, "fail verify");
    Check(verifySideEffects == 2, "DIAG-01 NOVA_VERIFY always preserves side effects in all profiles");
    Check(okCode == ErrorCode::Ok, "DIAG-01 NOVA_VERIFY true returns Ok");
    Check(failCode == ErrorCode::InvalidState, "DIAG-01 NOVA_VERIFY false returns ErrorCode");
    Check(GetAssertStats().verifyFailures == 1, "DIAG-01 NOVA_VERIFY failure counted");

    // Reentrant SetAssertHandler inside active callback must not deadlock and must detach cleanly.
    captured.reenterResetHandler = true;
    const uint32_t countBeforeReentrant = captured.count;
    (void)NOVA_VERIFY(false, ErrorCode::InvalidArgument, "reentrant detach");
    Check(captured.count == countBeforeReentrant + 1u && !captured.reenterResetHandler,
          "DIAG-01 reentrant SetAssertHandler runs without deadlock");
    (void)NOVA_VERIFY(false, ErrorCode::InvalidArgument, "after detach");
    Check(captured.count == countBeforeReentrant + 1u, "DIAG-01 detached handler no longer invoked");

    SetAssertHandler(nullptr, nullptr);

    // Unavailable metric contract: never silently return Available 0 for missing/unsampled/unsupported metrics.
    static DiagnosticsServer server;
    server.Reset();
    const MetricValue missing = server.QueryMetric(42u);
    Check(missing.state == MetricState::Unavailable && missing.reason == UnavailableReason::MissingMetric,
          "DIAG-01 missing metric returns Unavailable(MissingMetric)");

    MetricDesc badCard{};
    badCard.id = 1u;
    badCard.kind = MetricKind::Counter;
    badCard.unit = MetricUnit::Count;
    badCard.name = "bad_cardinality";
    badCard.maxLabelCardinality = 1000u;
    Check(server.RegisterMetric(badCard) == ErrorCode::InvalidArgument, "DIAG-01 high label cardinality rejected");

    MetricDesc drawCalls{};
    drawCalls.id = 10u;
    drawCalls.kind = MetricKind::Counter;
    drawCalls.unit = MetricUnit::Count;
    drawCalls.name = "draw_calls";
    drawCalls.maxLabelCardinality = 8u;
    Check(server.RegisterMetric(drawCalls) == ErrorCode::Ok, "DIAG-01 register counter metric");

    const MetricValue unsampled = server.QueryMetric(10u);
    Check(unsampled.state == MetricState::Unavailable && unsampled.reason == UnavailableReason::NoSamples,
          "DIAG-01 unsampled metric returns Unavailable(NoSamples) not 0");

    Check(server.Counter(10u, 0) == ErrorCode::Ok, "DIAG-01 record explicit zero sample");
    const MetricValue validZero = server.QueryMetric(10u);
    Check(validZero.state == MetricState::Available && validZero.value == 0.0,
          "DIAG-01 explicit zero sample is Available(0.0)");

    Check(server.MarkUnavailable(10u, UnavailableReason::UnsupportedBackend) == ErrorCode::Ok,
          "DIAG-01 mark unsupported");
    const MetricValue unsupported = server.QueryMetric(10u);
    Check(unsupported.state == MetricState::Unavailable && unsupported.reason == UnavailableReason::UnsupportedBackend,
          "DIAG-01 unsupported metric returns Unavailable(UnsupportedBackend)");
}

void TestDiag02DebugDraw(HeapAllocator& allocator, MemoryTagRegistry& memRegistry) {
#if NOVA_DIAG_ENABLE_DEBUG_DRAW
    DebugDrawCollector collector;
    DebugDrawBudget tightBudget{};
    tightBudget.maxLines2D = 16;
    tightBudget.maxRects2D = 4;
    tightBudget.maxCircles2D = 4;
    tightBudget.maxMarkers2D = 4;

    Check(collector.Initialize(allocator.Context(), tightBudget, &memRegistry) == ErrorCode::Ok,
          "DIAG-02 initialize tight collector");
    Check(memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes == collector.AllocatedBytes(),
          "DIAG-02 self-memory tracked under Diagnostics tag");
    Check(memRegistry.IsDiagnosticsWithinBudget(), "DIAG-02 diagnostics self-memory <= 8 MiB");

    collector.BeginFrame(1u, 0.016f);
    // 2D primitives in World & Screen space + persistent line.
    Check(collector.Draw2D().Line(Vec2(0.0f, 0.0f), Vec2(10.0f, 5.0f), ColorRGBA8(255, 0, 0), DebugDrawSpace::World,
                                  100u, 1u, 0.0f),
          "DIAG-02 2D world line");
    Check(collector.Draw2D().Line(Vec2(1.0f, 2.0f), Vec2(3.0f, 4.0f), ColorRGBA8(0, 255, 0), DebugDrawSpace::Screen,
                                  100u, 2u, 0.05f),
          "DIAG-02 2D screen persistent line");
    Check(collector.Draw2D().Rect(Rect2(Vec2(2.0f, 3.0f), Vec2(10.0f, 8.0f)), ColorRGBA8(0, 0, 255), false,
                                  DebugDrawSpace::World, 100u),
          "DIAG-02 2D rect");
    Check(collector.Draw2D().Circle(Vec2(5.0f, 5.0f), 3.0f, ColorRGBA8(255, 255, 0), 24u, DebugDrawSpace::Screen, 200u),
          "DIAG-02 2D circle world 200");
    Check(collector.Draw2D().WireframeMarker(Vec2(8.0f, 9.0f), 2.5f, ColorRGBA8(255, 0, 255), DebugDrawSpace::World,
                                             100u),
          "DIAG-02 2D marker");
    Check(collector.Draw2D().Circle(Vec2(2.0f, 3.0f), 1.5f, ColorRGBA8(40, 50, 60), 16u,
                                    DebugDrawSpace::World, 200u, 0u, 0.05f),
          "DIAG-02 persistent circle world 200");

    // Push past maxLines2D = 16 cap (already have 2 lines, push 20 more -> 14 accepted, 6 dropped).
    for (int i = 0; i < 20; ++i) {
        (void)collector.Draw2D().Line(Vec2(static_cast<float>(i), 0.0f), Vec2(static_cast<float>(i), 1.0f),
                                      ColorRGBA8(255, 255, 255), DebugDrawSpace::World, 100u);
    }
    collector.EndFrame();

    const DebugDrawFrameStats f1 = collector.Stats();
    Check(f1.lines2DCount == 16u, "DIAG-02 cap stops at 16 lines");
    Check(f1.frameDroppedPrimitives == 6u, "DIAG-02 records 6 dropped lines");
    Check(f1.budgetExceeded, "DIAG-02 marks budgetExceeded");
    Check(f1.rects2DCount == 1u && f1.circles2DCount == 2u && f1.markers2DCount == 1u, "DIAG-02 2D counts");

    // Next frame: single-frame primitives cleared; persistent ones (0.05s - 0.03s = 0.02s) remain.
    collector.BeginFrame(2u, 0.03f);
    collector.EndFrame();
    const DebugDrawFrameStats f2 = collector.Stats();
    Check(f2.lines2DCount == 1u, "DIAG-02 single-frame 2D lines cleared, persistent retained");
    Check(f2.rects2DCount == 0u && f2.circles2DCount == 1u && f2.markers2DCount == 0u,
          "DIAG-02 single-frame shapes cleared and persistent circle retained");
    Check(f2.frameDroppedPrimitives == 0u && !f2.budgetExceeded, "DIAG-02 per-frame drop state reset");

    // ClearWorld(200) clears world 200 circle while preserving world 100 line.
    collector.ClearWorld(200u);
    Check(collector.Circles2D().Size() == 0u && collector.Lines2D().Size() == 1u,
          "DIAG-02 ClearWorld isolates destroyed world");

    // Expire remaining persistent line on frame 3.
    collector.BeginFrame(3u, 0.03f);
    collector.EndFrame();
    Check(collector.Lines2D().Size() == 0u, "DIAG-02 expired persistent line cleared");
    collector.Shutdown();
    Check(memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes == 0u, "DIAG-02 tight collector zero leaked bytes");

    // 10K Debug Lines stress test + budget cap + zero leaks.
    DebugDrawBudget stressBudget{};
    stressBudget.maxLines2D = 10000;
    stressBudget.maxRects2D = 128;
    stressBudget.maxCircles2D = 128;
    stressBudget.maxMarkers2D = 128;

    Check(collector.Initialize(allocator.Context(), stressBudget, &memRegistry) == ErrorCode::Ok,
          "DIAG-02 10K lines collector init");
    Check(memRegistry.IsDiagnosticsWithinBudget(), "DIAG-02 10K collector within 8 MiB self-budget");

    for (uint64_t frame = 1; frame <= 3; ++frame) {
        NOVA_DEBUG_DRAW_BEGIN_FRAME(collector, frame, 0.016f);
        for (uint32_t i = 0; i < 10500u; ++i) {
            const float x = static_cast<float>(i) * 0.1f;
            NOVA_DEBUG_DRAW_LINE_2D(collector, Vec2(x, 0.0f), Vec2(x, 10.0f), ColorRGBA8(0, 255, 128),
                                    DebugDrawSpace::World, 1u, 0u, 0.0f);
        }
        NOVA_DEBUG_DRAW_END_FRAME(collector);
        const DebugDrawFrameStats s = collector.Stats();
        Check(s.lines2DCount == 10000u, "DIAG-02 10K cap held deterministically");
        Check(s.frameDroppedPrimitives == 500u && s.budgetExceeded, "DIAG-02 10K overflow counted (500)");
    }
    Check(collector.Stats().totalDroppedPrimitives == 1500u, "DIAG-02 cumulative drops across 3 frames == 1500");
    // Non-finite +Inf radius/extent/cellSize/durationSec guards + repeated Shutdown idempotence.
    collector.BeginFrame(4u, 0.016f);
    Check(!collector.Draw2D().Circle(Vec2(0.0f, 0.0f), INFINITY, ColorRGBA8(255, 0, 0)),
          "DIAG-02 Circle rejects +Inf radius");
    Check(!collector.Draw2D().WireframeMarker(Vec2(0.0f, 0.0f), INFINITY, ColorRGBA8(255, 0, 0)),
          "DIAG-02 Marker rejects +Inf extent");
    Check(!collector.Draw2D().Grid(Rect2(Vec2(0.0f, 0.0f), Vec2(10.0f, 10.0f)), INFINITY, ColorRGBA8(255, 0, 0)),
          "DIAG-02 Grid rejects +Inf cellSize");
    Check(!collector.Draw2D().Polyline(Span<const Vec2>(nullptr, 3), ColorRGBA8(255, 0, 0)),
          "DIAG-02 Polyline rejects null Span buffer");
    Check(collector.Draw2D().Line(Vec2(0.0f, 0.0f), Vec2(1.0f, 1.0f), ColorRGBA8(255, 0, 0), DebugDrawSpace::World, 1u,
                                  0u, INFINITY),
          "DIAG-02 Line sanitizes +Inf durationSec to single-frame");
    collector.EndFrame();
    collector.BeginFrame(5u, 0.016f);
    collector.EndFrame();
    Check(collector.Lines2D().Size() == 0u, "DIAG-02 +Inf durationSec line expires instead of sticking forever");
    collector.Shutdown();
    collector.Shutdown();
    Check(memRegistry.TagStats(MemoryTag::Diagnostics).liveBytes == 0u, "DIAG-02 10K stress zero memory leaks");
#else
    (void)allocator;
    (void)memRegistry;
    int sideEffects = 0;
    NOVA_DEBUG_DRAW(++sideEffects);
    NOVA_DEBUG_DRAW_BEGIN_FRAME(dummy, ++sideEffects, 0.016f);
    NOVA_DEBUG_DRAW_LINE_2D(dummy, (++sideEffects, Vec2(0.0f, 0.0f)), Vec2(1.0f, 1.0f), ColorRGBA8(255, 0, 0), 0, 1u,
                            0u, 0.0f);
    NOVA_DEBUG_DRAW_RECT_2D(dummy, (++sideEffects, Rect2()), ColorRGBA8(255, 0, 0), false, 0, 1u, 0u, 0.0f);
    NOVA_DEBUG_DRAW_CIRCLE_2D(dummy, (++sideEffects, Vec2()), 1.0f, ColorRGBA8(255, 0, 0), 16u, 0, 1u, 0u, 0.0f);
    NOVA_DEBUG_DRAW_MARKER_2D(dummy, (++sideEffects, Vec2()), 1.0f, ColorRGBA8(255, 0, 0), 0, 1u, 0u, 0.0f);
    NOVA_DEBUG_DRAW_END_FRAME(dummy);
    Check(sideEffects == 0, "DIAG-02 Shipping compiles out all DebugDraw macros with zero argument evaluation");
#endif
}

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
void TestFrameProfiler() {
    static FrameProfiler p;
    const auto& metrics = p.Metrics();
    using Stage = FrameProfiler::Stage;
    Check(metrics.RegisteredMetricCount() == 8 && !metrics.QueryMetric(FrameProfiler::CpuTickMs).IsAvailable(),
          "C23 initial gauges are unavailable");
    p.Begin(0.016, 1);
    p.RecordStage(Stage::Simulate, 1, 1000001);
    p.RecordStage(Stage::Simulate, 1000001, 3000001);
    p.RecordStage(Stage::Extract, 3000001, 3000001);
    p.RecordStage(Stage::Render, 3000001, 4000001);
    p.End(5000001, {0, 7, 13, 42, 1}, 2);
    const auto frame = p.Latest();
    Check(frame.attempt == 1 && metrics.QueryMetric(FrameProfiler::SimulateMs).value == 3.0 &&
              metrics.QueryMetric(FrameProfiler::CpuTickMs).value == 5.0 &&
              metrics.QueryMetric(FrameProfiler::ExtractMs).IsAvailable() &&
              metrics.QueryMetric(FrameProfiler::ExtractMs).value == 0.0 &&
              metrics.QueryMetric(FrameProfiler::GpuPassMs).reason == UnavailableReason::UnsupportedBackend,
          "C23 multi-step CPU accumulates, actual zero and unsupported GPU are distinct");
    Check(p.SubmitGpuPass(11, "World", 1) == ErrorCode::Ok &&
              p.SubmitGpuPass(11, "duplicate") == ErrorCode::AlreadyExists &&
              p.SubmitGpuPass(12, "Ui") == ErrorCode::Ok, "C23 GPU submissions");
    // Equal device, world, presentation, simulation tick and query on a different profiler.
    static FrameProfiler other;
    other.Begin(0.016, 1);
    other.RecordStage(Stage::Render, 1, 1000001);
    other.End(2000001, frame, 1);
    const auto second = other.Latest();
    GpuReadbackResult foreign{};
    foreign.queryId = 11;
    foreign.endTicks = 7654321;
    Check(other.SubmitGpuPass(11, "Other") == ErrorCode::Ok && second.attempt != frame.attempt &&
              p.CompleteGpuPass(second, foreign) == ErrorCode::StaleLease &&
              other.CompleteGpuPass(frame, foreign) == ErrorCode::StaleLease &&
              p.Gpu().PendingCount() == 2 && other.Gpu().PendingCount() == 1 &&
              !other.Metrics().QueryMetric(FrameProfiler::GpuPassMs).IsAvailable(),
          "C23 attempts from independent profilers cannot consume each other's queries");
    foreign.endTicks = 0;
    Check(other.CompleteGpuPass(second, foreign) == ErrorCode::Ok &&
              other.CompleteGpuPass(second, foreign) == ErrorCode::NotFound &&
              other.Metrics().QueryMetric(FrameProfiler::GpuPassMs).IsAvailable() &&
              other.Metrics().QueryMetric(FrameProfiler::GpuPassMs).value == 0.0 &&
              other.Metrics().QueryMetric(FrameProfiler::CpuTickMs).value == 2.0 &&
              other.Metrics().QueryMetric(FrameProfiler::RenderMs).value == 1.0,
          "C23 interleaved CPU records and a genuine zero GPU duration");
    p.Begin(0.0, 0);
    p.RecordStage(Stage::Render, 10, 9);
    p.End(0, {0, 0, 13, 42, 1}, 0);
    Check(p.Latest().attempt > second.attempt && p.Latest().attempt - frame.attempt > 1u &&
              p.Cpu().FrameIntervalHistogram().Count() == 2u && other.Cpu().FrameIntervalHistogram().Count() == 1u,
          "C23 attempt gaps do not add CPU intervals or inflate readback latency");
    Check(!metrics.QueryMetric(FrameProfiler::SimulateMs).IsAvailable() &&
              !metrics.QueryMetric(FrameProfiler::RenderMs).IsAvailable() &&
              !metrics.QueryMetric(FrameProfiler::CpuTickMs).IsAvailable() &&
              metrics.QueryMetric(FrameProfiler::Presented).value == 0.0 &&
              p.SubmitGpuPass(13, "Skipped") == ErrorCode::InvalidState, "C23 missing clock / no output clears CPU");
    p.Begin(0.016, 10);
    p.End(20, {0, 8, 14, 1, 1}, 1);
    GpuReadbackResult read{};
    read.queryId = 11;
    read.startTicks = 100;
    read.endTicks = 2000100;
    Check(p.CompleteGpuPass(p.Latest(), read) == ErrorCode::StaleLease && p.Gpu().PendingCount() == 2 &&
              p.CompleteGpuPass(frame, read) == ErrorCode::Ok &&
              p.GpuSubmission().worldKey == 13 && p.Latest().worldKey == 14 &&
              p.LatestGpuPass().readbackLatencyFrames == 1 && p.LatestGpuPass().submissionFrameId == 7 &&
              metrics.QueryMetric(FrameProfiler::GpuPassMs).value == 2.0, "C23 delayed readback stays with original world");
    p.OnDeviceLost();
    Check(metrics.QueryMetric(FrameProfiler::GpuPassMs).reason == UnavailableReason::DeviceLost &&
              p.Gpu().PendingCount() == 0 && p.GpuSubmission().attempt == 0, "C23 loss clears old data");
    p.Begin(0.01, 20);
    p.End(21, {0, 9, 14, 2, 2}, 1);
    read.disjoint = true;
    Check(p.SubmitGpuPass(11, "New") == ErrorCode::Ok &&
              p.CompleteGpuPass(frame, read) == ErrorCode::StaleLease &&
              p.CompleteGpuPass(p.Latest(), read) == ErrorCode::Ok &&
              metrics.QueryMetric(FrameProfiler::GpuPassMs).reason == UnavailableReason::GpuDisjoint &&
              p.WriteFailures() == 0, "C23 device replacement rejects stale readback before recycled query");
    read.disjoint = false;
    read.dropped = true;
    Check(p.SubmitGpuPass(12, "Direct") == ErrorCode::Ok &&
              p.CompleteGpuPass(p.Latest(), read) == ErrorCode::NotFound, "C23 unmatched query cannot retire a pass");
    read.queryId = 12;
    Check(p.CompleteGpuPass(p.Latest(), read) == ErrorCode::Ok &&
              metrics.QueryMetric(FrameProfiler::GpuPassMs).reason == UnavailableReason::Dropped &&
              p.Gpu().PendingCount() == 0, "C23 expired readback slot is dropped rather than charged as zero");

    // An old copy of the same query completion cannot be distinguished from a new
    // submission on the same attempt. Reserve its ID even when another pass ends.
    Check(p.SubmitGpuPass(11, "cross-queue", 1) == ErrorCode::AlreadyExists &&
              p.SubmitGpuPass(12, "retry") == ErrorCode::AlreadyExists &&
              p.CompleteGpuPass(p.Latest(), read) == ErrorCode::NotFound && p.Gpu().PendingCount() == 0,
          "C23 consumed query IDs stay reserved across passes and queues");
    p.Begin(0.01, 22);
    p.End(23, {0, 10, 14, 3, 2}, 1);
    const auto prior = p.Latest();
    Check(p.SubmitGpuPass(UINT32_MAX, "prior") == ErrorCode::Ok, "C23 retain one earlier query");
    p.Begin(0.01, 24);
    p.End(25, {0, 11, 14, 4, 2}, 1);
    const auto current = p.Latest();
    constexpr uint32_t limit = GpuTimestampCorrelator::kMaxPendingQueries;
    static_assert(limit == 64u);
    for (uint32_t id = 0; id < limit - 1u; ++id) {
        Check(p.SubmitGpuPass(id, "current") == ErrorCode::Ok, "C23 fill alongside an outstanding query");
    }
    const auto drops = p.Gpu().DroppedSubmissionCount();
    Check(p.SubmitGpuPass(UINT32_MAX, "live") == ErrorCode::AlreadyExists &&
              p.SubmitGpuPass(0, "live") == ErrorCode::AlreadyExists &&
              p.SubmitGpuPass(63, "full") == ErrorCode::OutOfCapacity && p.Gpu().PendingCount() == limit &&
              p.Gpu().DroppedSubmissionCount() == drops + 1u,
          "C23 65th in-flight query is refused without consuming an ID");
    read = {};
    read.queryId = UINT32_MAX;
    read.endTicks = 7654321;
    Check(p.CompleteGpuPass(prior, read) == ErrorCode::Ok && p.GpuSubmission().attempt == prior.attempt &&
              p.SubmitGpuPass(UINT32_MAX, "reused") == ErrorCode::Ok &&
              p.CompleteGpuPass(prior, read) == ErrorCode::StaleLease && p.Gpu().PendingCount() == limit,
          "C23 64th ID in this attempt can reuse the drained previous query");
    read.endTicks = 0;
    Check(p.CompleteGpuPass(current, read) == ErrorCode::Ok &&
              metrics.QueryMetric(FrameProfiler::GpuPassMs).IsAvailable() &&
              metrics.QueryMetric(FrameProfiler::GpuPassMs).value == 0.0,
          "C23 old payload did not overwrite a measured zero");
    for (uint32_t i = limit - 1u; i > 0u; --i) {
        read.queryId = i - 1u;
        Check(p.CompleteGpuPass(current, read) == ErrorCode::Ok, "C23 drain all other live IDs in reverse");
    }
    Check(p.Gpu().PendingCount() == 0 && p.SubmitGpuPass(0, "first") == ErrorCode::AlreadyExists &&
              p.SubmitGpuPass(UINT32_MAX, "last") == ErrorCode::AlreadyExists &&
              p.SubmitGpuPass(63, "65th") == ErrorCode::OutOfCapacity && p.Gpu().PendingCount() == 0 &&
              p.Gpu().DroppedSubmissionCount() == drops + 2u,
          "C23 65th distinct ID rejected after all 64 completed without leaving an orphan");
    p.Begin(0.01, 26);
    p.End(27, {0, 12, 14, 5, 2}, 1);
    const auto oldDevice = p.Latest();
    Check(p.SubmitGpuPass(0, "zero") == ErrorCode::Ok &&
              p.SubmitGpuPass(63, "previously refused") == ErrorCode::Ok,
          "C23 next attempt admits consumed and previously refused IDs");
    p.OnDeviceLost();
    p.Begin(0.01, 28);
    p.End(29, {0, 12, 14, 5, 3}, 1);
    Check(p.SubmitGpuPass(0, "replacement") == ErrorCode::Ok &&
              p.CompleteGpuPass(oldDevice, read) == ErrorCode::StaleLease &&
              p.CompleteGpuPass(p.Latest(), read) == ErrorCode::Ok && p.Gpu().PendingCount() == 0,
          "C23 after loss the replacement owns the new zero query");
}
#endif

void TestDiag03TelemetryAndGpuCorrelation() {
    // 1. Ring buffer overflow (DropNewest and OverwriteOldest).
    TelemetryRingBuffer<uint32_t, 4> dropRing(RingOverflowPolicy::DropNewest);
    for (uint32_t i = 1; i <= 6; ++i) {
        const bool pushed = dropRing.Push(i);
        Check(pushed == (i <= 4), "DIAG-03 DropNewest push boundary");
    }
    Check(dropRing.Size() == 4u && dropRing.DroppedCount() == 2u, "DIAG-03 DropNewest dropped count == 2");
    uint32_t val = 0;
    Check(dropRing.Pop(val) && val == 1u, "DIAG-03 DropNewest retains oldest");

    TelemetryRingBuffer<uint32_t, 4> overwriteRing(RingOverflowPolicy::OverwriteOldest);
    for (uint32_t i = 1; i <= 6; ++i) {
        Check(overwriteRing.Push(i), "DIAG-03 OverwriteOldest accepts push");
    }
    Check(overwriteRing.Size() == 4u && overwriteRing.OverwrittenCount() == 2u,
          "DIAG-03 OverwriteOldest overwritten count == 2");
    Check(overwriteRing.Pop(val) && val == 3u, "DIAG-03 OverwriteOldest keeps newest FIFO window");

    // 2. Mergeable Histogram (NEVER average p95 across threads!).
    Histogram emptyHist;
    Check(!emptyHist.P50().IsAvailable() && emptyHist.P50().reason == UnavailableReason::NoSamples,
          "DIAG-03 empty histogram reports Unavailable(NoSamples)");
    Check(!emptyHist.RecordMs(-1.0) && !emptyHist.RecordMs(NAN) && emptyHist.InvalidCount() == 2u,
          "DIAG-03 invalid samples rejected and counted");

    Histogram threadA;
    Histogram threadB;
    for (int i = 0; i < 100; ++i) {
        Check(threadA.RecordMs(1.0), "DIAG-03 record threadA 1ms");
        Check(threadB.RecordMs(10.0), "DIAG-03 record threadB 10ms");
    }
    Histogram merged = threadA;
    merged.Merge(threadB);
    const MetricValue mergedP50 = merged.P50();
    const MetricValue mergedP95 = merged.P95();
    const MetricValue mergedP99 = merged.P99();
    const MetricValue mergedMax = merged.Max();
    Check(merged.Count() == 200u, "DIAG-03 merged count == 200");
    Check(mergedP50.IsAvailable() && mergedP50.value >= 0.9 && mergedP50.value <= 1.2,
          "DIAG-03 merged p50 reflects true distribution (~1ms)");
    Check(mergedP95.IsAvailable() && mergedP95.value >= 9.5 && mergedP95.value <= 10.5,
          "DIAG-03 merged p95 is ~10ms (not averaged 5.5ms)");
    Check(mergedP99.IsAvailable() && mergedP99.value >= 9.5 && mergedP99.value <= 10.5, "DIAG-03 merged p99 ~10ms");
    Check(mergedMax.IsAvailable() && fabs(mergedMax.value - 10.0) < 0.01, "DIAG-03 merged max == 10.0ms");

    // 3. CPU Profiler & Cross-thread scope rejection & Shipping trace compile-out.
    static CpuProfiler cpu;
    cpu.Reset();
    const CpuScopeToken t1 = cpu.BeginScope("SceneStep", 10u, 1u, 1000000u, 55u);
    Check(t1.active, "DIAG-03 BeginScope active");
    Check(cpu.EndScope(t1, 2u, 2000000u) == ErrorCode::CrossContext,
          "DIAG-03 cross-thread EndScope rejected with CrossContext");
    Check(cpu.CrossThreadRejectCount() == 1u, "DIAG-03 cross-thread reject counted");
    Check(cpu.EndScope(t1, 1u, 3500000u) == ErrorCode::Ok, "DIAG-03 matching-thread EndScope succeeds");
    const Histogram* sceneHist = cpu.FindScopeHistogram("SceneStep");
    Check(sceneHist != nullptr && sceneHist->Count() == 1u && fabs(sceneHist->Max().value - 2.5) < 0.01,
          "DIAG-03 CPU scope histogram records 2.5ms");

    uint64_t macroClock = 1000000u;
    {
        NOVA_PROFILE_SCOPE(cpu, "MacroScope", 11u, 1u, &StepClockNs, &macroClock);
    }
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    Check(macroClock == 1500000u, "DIAG-03 Development/Debug evaluates NOVA_PROFILE_SCOPE");
    Check(cpu.FindScopeHistogram("MacroScope") != nullptr && cpu.FindScopeHistogram("MacroScope")->Count() == 1u,
          "DIAG-03 NOVA_PROFILE_SCOPE records sample");
#else
    Check(macroClock == 1000000u, "DIAG-03 Shipping compiles out NOVA_PROFILE_SCOPE without clock eval");
#endif

    // 4. GPU Timestamp Delayed Readback Correlation (N+2 frames, wraparound, unsupported, disjoint, deviceLost).
    static GpuTimestampCorrelator gpu;
    gpu.Reset();
    Check(gpu.SubmitPass(100u, 1u, "ShadowPass", 0u) == ErrorCode::Ok, "DIAG-03 submit frame 100 q1");
    Check(gpu.SubmitPass(100u, 1u, "DupQuery", 0u) == ErrorCode::AlreadyExists, "DIAG-03 duplicate queryId rejected");
    Check(gpu.SubmitPass(101u, 2u, "MainPass", 0u) == ErrorCode::Ok, "DIAG-03 submit frame 101 q2");
    Check(gpu.SubmitPass(102u, 3u, "ComputePass", 1u) == ErrorCode::Ok, "DIAG-03 submit frame 102 q3");
    Check(gpu.SubmitPass(103u, 4u, "PostPass", 0u) == ErrorCode::Ok, "DIAG-03 submit frame 103 q4");
    Check(gpu.SubmitPass(104u, 5u, "InFlightPass", 0u) == ErrorCode::Ok, "DIAG-03 submit frame 104 q5");

    // Delayed N+2 readback for frame 100 with 32-bit counter wraparound:
    // delta = (0x00000100 - 0xFFFFFF00) & 0xFFFFFFFF = 0x200 = 512 ticks * 10000 ns = 5.12 ms
    GpuReadbackResult rb1{};
    rb1.queryId = 1u;
    rb1.readbackFrameId = 102u;
    rb1.startTicks = 0xFFFFFF00u;
    rb1.endTicks = 0x00000100u;
    rb1.tickWrapMask = 0xFFFFFFFFu;
    rb1.timestampPeriodNs = 10000.0;
    rb1.timestampSupported = true;
    GpuPassSample s1{};
    Check(gpu.CompleteReadback(rb1, s1) == ErrorCode::Ok, "DIAG-03 delayed readback q1 completes");
    Check(s1.submissionFrameId == 100u && s1.readbackFrameId == 102u && s1.readbackLatencyFrames == 2u,
          "DIAG-03 delayed readback correlates to exact submissionFrameId (N+2)");
    Check(s1.durationMs.state == MetricState::Available && fabs(s1.durationMs.value - 5.12) < 0.001,
          "DIAG-03 wrap-safe GPU timestamp duration == 5.12ms");

    // Missing GPU timestamp support -> Unavailable(UnsupportedBackend), NEVER 0!
    GpuReadbackResult rb2{};
    rb2.queryId = 2u;
    rb2.readbackFrameId = 103u;
    rb2.timestampSupported = false;
    GpuPassSample s2{};
    Check(gpu.CompleteReadback(rb2, s2) == ErrorCode::Ok, "DIAG-03 unsupported backend readback completes");
    Check(s2.submissionFrameId == 101u && s2.durationMs.state == MetricState::Unavailable &&
                  s2.durationMs.reason == UnavailableReason::UnsupportedBackend,
          "DIAG-03 missing GPU timestamp marks Unavailable(UnsupportedBackend) not 0");

    // Disjoint clock -> Unavailable(GpuDisjoint), NEVER 0!
    GpuReadbackResult rb3{};
    rb3.queryId = 3u;
    rb3.readbackFrameId = 104u;
    rb3.startTicks = 100u;
    rb3.endTicks = 900u;
    rb3.timestampPeriodNs = 1000.0;
    rb3.timestampSupported = true;
    rb3.disjoint = true;
    GpuPassSample s3{};
    Check(gpu.CompleteReadback(rb3, s3) == ErrorCode::Ok, "DIAG-03 disjoint readback completes");
    Check(s3.submissionFrameId == 102u && s3.durationMs.state == MetricState::Unavailable &&
                  s3.durationMs.reason == UnavailableReason::GpuDisjoint,
          "DIAG-03 disjoint GPU timestamp marks Unavailable(GpuDisjoint) not 0");

    // DeviceLost on readback -> Unavailable(DeviceLost), plus remaining pending drained as DeviceLost.
    GpuReadbackResult rb4{};
    rb4.queryId = 4u;
    rb4.readbackFrameId = 105u;
    rb4.timestampSupported = true;
    rb4.deviceLost = true;
    GpuPassSample s4{};
    Check(gpu.CompleteReadback(rb4, s4) == ErrorCode::Ok, "DIAG-03 deviceLost readback completes");
    Check(s4.durationMs.state == MetricState::Unavailable && s4.durationMs.reason == UnavailableReason::DeviceLost,
          "DIAG-03 deviceLost readback marks Unavailable(DeviceLost)");

    gpu.OnDeviceLost(105u);
    Check(gpu.PendingCount() == 0u, "DIAG-03 OnDeviceLost drains all pending queries");
    GpuPassSample s5{};
    Check(gpu.FindSampleByFrameAndQuery(104u, 5u, s5) && s5.durationMs.state == MetricState::Unavailable &&
                  s5.durationMs.reason == UnavailableReason::DeviceLost,
          "DIAG-03 pending query on DeviceLost recorded as Unavailable(DeviceLost)");
    Check(gpu.UnavailableSampleCount() == 4u, "DIAG-03 unavailable GPU sample count == 4");

    // 5. CpuProfiler 64-item EventRing DropNewest overflow & GpuTimestampCorrelator 64-pending/64-completed limits.
    cpu.Reset();
    for (uint32_t i = 0u; i < CpuProfiler::kEventRingCapacity + 5u; ++i) {
        const CpuScopeToken tok = cpu.BeginScope("HotPass", static_cast<uint64_t>(i + 1u), 1u,
                                                 static_cast<uint64_t>(i) * 100000u, static_cast<uint64_t>(i));
        Check(tok.active, "DIAG-03 CpuProfiler BeginScope succeeds while closing each scope");
        Check(cpu.EndScope(tok, 1u, static_cast<uint64_t>(i) * 100000u + 50000u) == ErrorCode::Ok,
              "DIAG-03 CpuProfiler EndScope succeeds");
    }
    Check(cpu.EventRing().Size() == CpuProfiler::kEventRingCapacity && cpu.EventRing().DroppedCount() == 5u,
          "DIAG-03 CpuProfiler 64-item event ring drops newest on overflow and counts drops");
    const Histogram* hotHist = cpu.FindScopeHistogram("HotPass");
    Check(hotHist != nullptr && hotHist->Count() == CpuProfiler::kEventRingCapacity + 5u,
          "DIAG-03 CpuProfiler histogram still aggregates all 69 samples");

    gpu.Reset();
    for (uint32_t q = 1u; q <= GpuTimestampCorrelator::kMaxPendingQueries; ++q) {
        Check(gpu.SubmitPass(static_cast<uint64_t>(q), q, "BatchPass", 0u) == ErrorCode::Ok,
              "DIAG-03 GPU correlator accepts up to 64 pending queries");
    }
    Check(gpu.SubmitPass(65u, 65u, "OverflowPass", 0u) == ErrorCode::OutOfCapacity &&
                  gpu.DroppedSubmissionCount() == 1u,
          "DIAG-03 GPU correlator rejects 65th pending query with OutOfCapacity and counts drop");
    for (uint32_t q = 1u; q <= GpuTimestampCorrelator::kMaxPendingQueries; ++q) {
        GpuReadbackResult rb{};
        rb.queryId = q;
        rb.readbackFrameId = static_cast<uint64_t>(q) + 2u;
        rb.startTicks = 1000u;
        rb.endTicks = 2000u;
        rb.timestampPeriodNs = 1000.0;
        GpuPassSample out{};
        Check(gpu.CompleteReadback(rb, out) == ErrorCode::Ok && out.submissionFrameId == static_cast<uint64_t>(q),
              "DIAG-03 GPU correlator drains pending query back to exact submissionFrameId");
    }
    // Submit and complete 3 more to exercise 64-item completed ring overwrite.
    for (uint32_t q = 101u; q <= 103u; ++q) {
        Check(gpu.SubmitPass(static_cast<uint64_t>(q), q, "WrapPass", 0u) == ErrorCode::Ok,
              "DIAG-03 GPU submit after drain");
        GpuReadbackResult rb{};
        rb.queryId = q;
        rb.readbackFrameId = static_cast<uint64_t>(q) + 2u;
        rb.startTicks = 1000u;
        rb.endTicks = 2500u;
        rb.timestampPeriodNs = 1000.0;
        GpuPassSample out{};
        Check(gpu.CompleteReadback(rb, out) == ErrorCode::Ok, "DIAG-03 GPU complete after drain");
    }
    Check(gpu.CompletedSamples().Size() == GpuTimestampCorrelator::kMaxCompletedSamples &&
                  gpu.CompletedSamples().OverwrittenCount() == 3u,
          "DIAG-03 GPU 64-item completed ring overwrites oldest and counts overwrites");
}

void TestWave3SubsystemTelemetry(HeapAllocator& allocator) {
    static_assert(std::is_trivially_copyable_v<JobPoolTelemetry>, "JobPoolTelemetry must be trivially copyable");
    static_assert(std::is_trivially_copyable_v<UiSubsystemTelemetry>, "UiSubsystemTelemetry must be trivially copyable");
    static_assert(std::is_trivially_copyable_v<VfxSubsystemTelemetry>, "VfxSubsystemTelemetry must be trivially copyable");
    static_assert(std::is_trivially_copyable_v<ScriptHotReloadTelemetry>,
                  "ScriptHotReloadTelemetry must be trivially copyable");
    static_assert(std::is_trivially_copyable_v<MemoryResidencyTelemetry>,
                  "MemoryResidencyTelemetry must be trivially copyable");
    static_assert(std::is_trivially_copyable_v<FrameTimingTelemetry>,
                  "FrameTimingTelemetry must be trivially copyable");
    static_assert(std::is_trivially_copyable_v<RenderBatchShaderTelemetry>,
                  "RenderBatchShaderTelemetry must be trivially copyable");

#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    const uint64_t allocsBefore = allocator.TotalAllocationCount();
    const uint64_t activeBefore = allocator.ActiveCount();
    const uint64_t bytesBefore = allocator.ActiveBytes();

    TelemetryCollector collector;
    Check(collector.Sequence() == 0u && collector.PresentMask() == 0u && !collector.HasAnySubsystem(),
          "C23-W3 fresh TelemetryCollector starts empty at sequence 0");

    char emptyJson[256]{};
    bool emptyTrunc = true;
    const size_t emptyLen = collector.ExportJson(emptyJson, sizeof(emptyJson), &emptyTrunc);
    Check(!emptyTrunc && emptyLen == strlen(emptyJson) &&
              strcmp(emptyJson, "{\"sequence\":\"0\",\"jobs\":null,\"uiTheme\":null,\"vfx\":null,\"scripting\":null}") == 0,
          "C23-W3 empty TelemetryCollector exports deterministic null sections");

    JobPoolTelemetry jobs{};
    jobs.requestedPolicy = -1;
    jobs.activeWorkers = 4u;
    jobs.waves = 12u;
    jobs.claimed = UINT64_C(9007199254740995); // > 2^53 lossless check
    jobs.returned = UINT64_C(9007199254740995);
    jobs.stolen = 7u;
    jobs.queuePeak = 18u;
    const uint64_t seq1 = collector.UpdateJobs(jobs);
    Check(seq1 == 1u && collector.Sequence() == 1u && collector.HasJobs() && !collector.HasUi(),
          "C23-W3 UpdateJobs stamps monotonic sequence 1");

    const uint64_t seq2 = collector.UpdateUi(StringView("dark_\"hc\"\\v1"), 5u, 14u, 2u, 1u);
    Check(seq2 == 2u && collector.Sequence() == 2u && collector.HasUi(),
          "C23-W3 UpdateUi stamps monotonic sequence 2");

    VfxSubsystemTelemetry vfx{};
    vfx.activeInstances = 32u;
    vfx.activeGpuGroups = 3u;
    vfx.activeCpuGroups = 1u;
    vfx.droppedSpawns = 4u;
    vfx.fallbackCount = 1u;
    const uint64_t seq3 = collector.UpdateVfx(vfx);
    Check(seq3 == 3u && collector.Sequence() == 3u && collector.HasVfx(),
          "C23-W3 UpdateVfx stamps monotonic sequence 3");

    ScriptHotReloadTelemetry script{};
    script.reloadGeneration = 9u;
    script.lastReloadDurationUs = 420u;
    script.structuredErrorCount = 2u;
    script.activeAliasCount = 6u;
    const uint64_t seq4 = collector.UpdateScripting(script);
    Check(seq4 == 4u && collector.Sequence() == 4u && collector.HasScripting(),
          "C23-W3 UpdateScripting stamps monotonic sequence 4");

    const SubsystemTelemetrySnapshot snap = collector.CaptureSnapshot();
    Check(snap.sequence == 4u && snap.jobsSequence == 1u && snap.uiSequence == 2u && snap.vfxSequence == 3u &&
              snap.scriptingSequence == 4u && snap.HasJobs() && snap.HasUi() && snap.HasVfx() && snap.HasScripting(),
          "C23-W3 CaptureSnapshot preserves per-subsystem monotonic sequences and fields");
    Check(snap.jobs.requestedPolicy == -1 && snap.jobs.activeWorkers == 4u &&
              snap.jobs.claimed == UINT64_C(9007199254740995) && snap.jobs.queuePeak == 18u,
          "C23-W3 JobPoolTelemetry snapshot values exact");
    Check(strcmp(snap.ui.activeThemeId, "dark_\"hc\"\\v1") == 0 && snap.ui.textLayoutEpoch == 5u &&
              snap.ui.colorEmojiGlyphCount == 14u && snap.ui.virtualListActiveCount == 2u &&
              snap.ui.activeToastCount == 1u,
          "C23-W3 UiSubsystemTelemetry snapshot values exact");
    Check(snap.vfx.activeInstances == 32u && snap.vfx.activeGpuGroups == 3u && snap.vfx.activeCpuGroups == 1u &&
              snap.vfx.droppedSpawns == 4u && snap.vfx.fallbackCount == 1u,
          "C23-W3 VfxSubsystemTelemetry snapshot values exact");
    Check(snap.scripting.reloadGeneration == 9u && snap.scripting.lastReloadDurationUs == 420u &&
              snap.scripting.structuredErrorCount == 2u && snap.scripting.activeAliasCount == 6u,
          "C23-W3 ScriptHotReloadTelemetry snapshot values exact");

    // Deterministic JSON export + escaping + lossless 64-bit decimal strings.
    char jsonA[1024]{};
    char jsonB[1024]{};
    bool truncA = true;
    bool truncB = true;
    const size_t lenA = collector.ExportJson(jsonA, sizeof(jsonA), &truncA);
    const size_t lenB = collector.ExportJson(jsonB, sizeof(jsonB), &truncB);
    Check(!truncA && !truncB && lenA == lenB && lenA == strlen(jsonA) && memcmp(jsonA, jsonB, lenA + 1u) == 0,
          "C23-W3 repeated ExportJson is byte-for-byte deterministic");

    const StringView jsonView(jsonA, lenA);
    Check(ContainsSubstring(jsonView, "\"sequence\":\"4\"") &&
              ContainsSubstring(jsonView, "\"requestedPolicy\":-1") &&
              ContainsSubstring(jsonView, "\"claimed\":\"9007199254740995\"") &&
              ContainsSubstring(jsonView, "\"activeThemeId\":\"dark_\\u0022hc\\u0022\\u005cv1\"") &&
              ContainsSubstring(jsonView, "\"colorEmojiGlyphCount\":14") &&
              ContainsSubstring(jsonView, "\"activeGpuGroups\":3") &&
              ContainsSubstring(jsonView, "\"activeCpuGroups\":1") &&
              ContainsSubstring(jsonView, "\"fallbackCount\":\"1\"") &&
              ContainsSubstring(jsonView, "\"reloadGeneration\":\"9\"") &&
              ContainsSubstring(jsonView, "\"lastReloadDurationUs\":\"420\"") &&
              ContainsSubstring(jsonView, "\"structuredErrorCount\":2") &&
              ContainsSubstring(jsonView, "\"activeAliasCount\":6") &&
              !ContainsSubstring(jsonView, "\"memoryResidency\":") &&
              !ContainsSubstring(jsonView, "\"frameTiming\":") &&
              !ContainsSubstring(jsonView, "\"renderBatchShader\":"),
          "C23-W3 ExportJson contains all canonical escaped fields and omits unpopulated optional sections");

    // Second independent collector with identical sequence produces byte-identical JSON.
    TelemetryCollector mirror;
    (void)mirror.UpdateJobs(jobs);
    (void)mirror.UpdateUi(StringView("dark_\"hc\"\\v1"), 5u, 14u, 2u, 1u);
    (void)mirror.UpdateVfx(vfx);
    (void)mirror.UpdateScripting(script);
    char jsonMirror[1024]{};
    bool truncMirror = true;
    const size_t lenMirror = mirror.ExportJson(jsonMirror, sizeof(jsonMirror), &truncMirror);
    Check(!truncMirror && lenMirror == lenA && memcmp(jsonMirror, jsonA, lenA + 1u) == 0,
          "C23-W3 independent collectors produce identical JSON");

    // Truncation safety & canary guard.
    char canary[48]{};
    memset(canary, 'Z', sizeof(canary));
    bool truncSmall = false;
    const size_t smallWritten = collector.ExportJson(canary, 32u, &truncSmall);
    Check(truncSmall && smallWritten == 31u && canary[31] == '\0' && canary[32] == 'Z',
          "C23-W3 ExportJson truncation bounds respected and canary untouched");
    bool truncZero = false;
    Check(collector.ExportJson(canary, 0u, &truncZero) == 0u && truncZero,
          "C23-W3 ExportJson capacity=0 returns 0 and marks truncated");

    // Unterminated 64-byte activeThemeId input is safely bounded to 63 bytes + NUL.
    UiSubsystemTelemetry rawUi{};
    memset(rawUi.activeThemeId, 'T', sizeof(rawUi.activeThemeId));
    rawUi.textLayoutEpoch = 99u;
    const uint64_t seq5 = collector.UpdateUi(rawUi);
    const SubsystemTelemetrySnapshot boundedSnap = collector.CaptureSnapshot();
    Check(seq5 == 5u && boundedSnap.ui.activeThemeId[63] == '\0' && strlen(boundedSnap.ui.activeThemeId) == 63u,
          "C23-W3 unterminated activeThemeId safely bounded to 63 bytes + NUL");

    // ClearSubsystem & Reset preserve strictly monotonic sequence.
    collector.ClearSubsystem(SubsystemTelemetryMask::Vfx);
    Check(!collector.HasVfx() && collector.HasJobs() && collector.Sequence() == 6u,
          "C23-W3 ClearSubsystem clears only VFX and advances monotonic sequence");
    collector.Reset();
    Check(!collector.HasAnySubsystem() && collector.Sequence() == 6u,
          "C23-W3 Reset clears all subsystems without regressing sequence");

    // Hot-path zero-allocation loop (1000 updates + snapshot + JSON export).
    for (uint32_t i = 0u; i < 250u; ++i) {
        jobs.waves = i;
        NOVA_TELEMETRY_UPDATE_JOBS(collector, jobs);
        NOVA_TELEMETRY_UPDATE_UI(collector, rawUi);
        NOVA_TELEMETRY_UPDATE_VFX(collector, vfx);
        NOVA_TELEMETRY_UPDATE_SCRIPTING(collector, script);
    }
    Check(collector.Sequence() == 1006u, "C23-W3 1000 hot-path macro updates strictly monotonic");

    // Wave 10: MemoryResidencyTelemetry direct updates, lossless 64-bit JSON export,
    // ClearSubsystem, zero-alloc hot updates, and HostMemoryTrimCoordinator/Residency bridge.
    {
        MemoryResidencyTelemetry mem{};
        mem.totalActiveBytes = UINT64_C(9007199254741234); // > 2^53 lossless check
        mem.globalPeakBytes = UINT64_C(9007199254749999);
        mem.liveAllocCount = 12345u;
        mem.refusedFreeRetries = 7u;
        mem.lastTrimReclaimedBytes = 2097152u;
        mem.lastTrimSkippedPinnedPools = 2u;
        const uint64_t expectedHist[MemoryResidencyTelemetry::kSizeHistogramBuckets] = {
                64u, 256u, 1024u, 4096u, 16384u, 65536u, 262144u, 524288u};
        for (size_t i = 0u; i < MemoryResidencyTelemetry::kSizeHistogramBuckets; ++i) {
            mem.sizeHistogram[i] = expectedHist[i];
        }

        const uint64_t memSeq = collector.UpdateMemoryResidency(mem);
        Check(memSeq == 1007u && collector.HasMemoryResidency(),
              "C23-W10 UpdateMemoryResidency stamps monotonic sequence and sets mask");

        const SubsystemTelemetrySnapshot memSnap = collector.CaptureSnapshot();
        Check(memSnap.HasMemoryResidency() && memSnap.memoryResidencySequence == 1007u &&
                      memSnap.memoryResidency.totalActiveBytes == UINT64_C(9007199254741234) &&
                      memSnap.memoryResidency.globalPeakBytes == UINT64_C(9007199254749999) &&
                      memSnap.memoryResidency.liveAllocCount == 12345u &&
                      memSnap.memoryResidency.refusedFreeRetries == 7u &&
                      memSnap.memoryResidency.lastTrimReclaimedBytes == 2097152u &&
                      memSnap.memoryResidency.lastTrimSkippedPinnedPools == 2u &&
                      memSnap.memoryResidency.sizeHistogram[0] == 64u &&
                      memSnap.memoryResidency.sizeHistogram[7] == 524288u,
              "C23-W10 CaptureSnapshot preserves MemoryResidencyTelemetry fields and 8-bucket histogram");

        char memJsonA[1536]{};
        char memJsonB[1536]{};
        bool memTruncA = true;
        bool memTruncB = true;
        const size_t memLenA = collector.ExportJson(memJsonA, sizeof(memJsonA), &memTruncA);
        const size_t memLenB = collector.ExportJson(memJsonB, sizeof(memJsonB), &memTruncB);
        Check(!memTruncA && !memTruncB && memLenA == memLenB && memLenA == strlen(memJsonA) &&
                      memcmp(memJsonA, memJsonB, memLenA + 1u) == 0,
              "C23-W10 ExportJson with memoryResidency is byte-for-byte deterministic");
        const StringView memView(memJsonA, memLenA);
        Check(ContainsSubstring(memView, "\"memoryResidency\":{\"sequence\":\"1007\"") &&
                      ContainsSubstring(memView, "\"totalActiveBytes\":\"9007199254741234\"") &&
                      ContainsSubstring(memView, "\"globalPeakBytes\":\"9007199254749999\"") &&
                      ContainsSubstring(memView, "\"liveAllocCount\":\"12345\"") &&
                      ContainsSubstring(memView, "\"refusedFreeRetries\":\"7\"") &&
                      ContainsSubstring(memView, "\"lastTrimReclaimedBytes\":\"2097152\"") &&
                      ContainsSubstring(memView, "\"lastTrimSkippedPinnedPools\":2") &&
                      ContainsSubstring(
                              memView,
                              "\"sizeHistogram\":[\"64\",\"256\",\"1024\",\"4096\",\"16384\",\"65536\",\"262144\",\"524288\"]}"),
              "C23-W10 ExportJson emits canonical memoryResidency JSON with 8-bucket histogram");

        // Clearing MemoryResidency restores byte-identical output without "memoryResidency" key.
        collector.ClearSubsystem(SubsystemTelemetryMask::MemoryResidency);
        Check(!collector.HasMemoryResidency() && collector.Sequence() == 1008u,
              "C23-W10 ClearSubsystem(MemoryResidency) clears flag and advances sequence");
        char clearedJson[1536]{};
        bool clearedTrunc = true;
        const size_t clearedLen = collector.ExportJson(clearedJson, sizeof(clearedJson), &clearedTrunc);
        Check(!clearedTrunc && !ContainsSubstring(StringView(clearedJson, clearedLen), "\"memoryResidency\":"),
              "C23-W10 ExportJson omits memoryResidency again after ClearSubsystem");

        // Hot-path zero-allocation macro updates for MemoryResidency.
        for (uint32_t i = 0u; i < 100u; ++i) {
            mem.liveAllocCount = 100u + i;
            NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(collector, mem);
        }
        Check(collector.Sequence() == 1108u && collector.HasMemoryResidency(),
              "C23-W10 100 hot-path NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY macro updates succeed");
    }

    // Wave 10 pressure-transition bridge: MemoryPressureController + HostMemoryTrimCoordinator +
    // MemoryDomainResidencyReport -> TelemetryCollector (zero heap allocations).
    {
        struct MockTrimPool final : IReclaimableMemoryPool {
            const char* name = "";
            MemoryDomainId domain = kInvalidMemoryDomain;
            uint64_t resident = 0u;
            uint64_t reclaimable = 0u;
            bool pinned = false;
            bool refuseReturn = false;
            uint64_t refuseRetries = 0u;
            MemoryDomainResidencyReport* report = nullptr;

            const char* PoolName() const noexcept override { return name; }
            MemoryDomainId Domain() const noexcept override { return domain; }
            uint64_t ResidentBytes() const noexcept override { return resident; }
            uint64_t ReclaimableBytes() const noexcept override { return reclaimable; }
            bool IsPinnedOrInFlight() const noexcept override { return pinned; }

            MemoryPoolTrimOutcome TrimBytes(uint64_t targetBytes) noexcept override {
                MemoryPoolTrimOutcome out{};
                if (pinned) {
                    out.status = MemoryPoolTrimStatus::PinnedOrInFlight;
                    out.residentBytesAfter = resident;
                    return out;
                }
                if (refuseReturn) {
                    out.status = MemoryPoolTrimStatus::RefusedHostReturn;
                    out.residentBytesAfter = resident;
                    out.refusedHostReturnRetries = refuseRetries;
                    return out;
                }
                const uint64_t freed = (targetBytes < reclaimable) ? targetBytes : reclaimable;
                resident -= freed;
                reclaimable -= freed;
                if (report != nullptr && freed > 0u) {
                    (void)report->RecordFree(domain, freed);
                }
                out.status = MemoryPoolTrimStatus::Trimmed;
                out.reclaimedBytes = freed;
                out.residentBytesAfter = resident;
                return out;
            }
        };

        static MemoryDomainResidencyReport residencyReport;
        static HostMemoryTrimCoordinator trimCoordinator;
        static MemoryTagRegistry pressureReg;
        static MemoryPressureController pressureCtrl;
        static ReclaimPassSummary passSummary;
        static TelemetryCollector bridgeTelemetry;

        residencyReport.Reset();
        pressureReg.Reset();
        pressureCtrl.ClearCallbacks();
        bridgeTelemetry.Reset();

        const MemoryDomainId rootDomain = residencyReport.RegisterDomain("Root");
        const MemoryDomainId cacheDomain = residencyReport.RegisterDomain("AssetCache", rootDomain);
        const MemoryDomainId gpuPinnedDomain = residencyReport.RegisterDomain("PinnedAtlas", rootDomain);
        const MemoryDomainId refusedDomain = residencyReport.RegisterDomain("LockedPages", rootDomain);

        // Populate all 8 size buckets plus one reclaimable 2 MiB block in cacheDomain.
        const uint64_t bucketSamples[8] = {32u, 128u, 512u, 2048u, 8192u, 32768u, 131072u, UINT64_C(2) * 1024u * 1024u};
        for (size_t i = 0u; i < 8u; ++i) {
            Check(residencyReport.RecordAllocate(cacheDomain, bucketSamples[i]),
                  "C23-W10 residencyReport records allocation in size bucket");
        }
        Check(residencyReport.RecordAllocate(gpuPinnedDomain, UINT64_C(512) * 1024u),
              "C23-W10 residencyReport records pinned pool allocation");
        Check(residencyReport.RecordAllocate(refusedDomain, UINT64_C(256) * 1024u),
              "C23-W10 residencyReport records refused pool allocation");

        const uint64_t expectedPeakBytes = residencyReport.GlobalPeakHighWatermarkBytes();

        MockTrimPool cachePool{};
        cachePool.name = "AssetCachePool";
        cachePool.domain = cacheDomain;
        cachePool.resident = UINT64_C(2) * 1024u * 1024u;
        cachePool.reclaimable = UINT64_C(2) * 1024u * 1024u;
        cachePool.report = &residencyReport;

        MockTrimPool pinnedPool{};
        pinnedPool.name = "PinnedAtlasPool";
        pinnedPool.domain = gpuPinnedDomain;
        pinnedPool.resident = UINT64_C(512) * 1024u;
        pinnedPool.reclaimable = UINT64_C(512) * 1024u;
        pinnedPool.pinned = true;

        MockTrimPool refusedPool{};
        refusedPool.name = "LockedPagesPool";
        refusedPool.domain = refusedDomain;
        refusedPool.resident = UINT64_C(256) * 1024u;
        refusedPool.reclaimable = UINT64_C(256) * 1024u;
        refusedPool.refuseReturn = true;
        refusedPool.refuseRetries = 3u;

        trimCoordinator.AttachResidencyReport(&residencyReport);
        const TrimPoolHandle hPinned = trimCoordinator.RegisterPool(&pinnedPool, kTrimPriorityCritical, true);
        const TrimPoolHandle hCache = trimCoordinator.RegisterPool(&cachePool, kTrimPriorityHigh, false);
        const TrimPoolHandle hRefused = trimCoordinator.RegisterPool(&refusedPool, kTrimPriorityNormal, false);
        Check(hPinned.IsValid() && hCache.IsValid() && hRefused.IsValid(),
              "C23-W10 HostMemoryTrimCoordinator registers all 3 test pools");

        MemoryBudgetConfig budget{};
        budget.softThresholdBytes = UINT64_C(4) * 1024u * 1024u;
        budget.hardThresholdBytes = UINT64_C(6) * 1024u * 1024u;
        Check(pressureCtrl.Configure(budget) == ErrorCode::Ok, "C23-W10 configure pressure budget");
        Check(pressureReg.RecordAlloc(MemoryTag::Core, UINT64_C(4) * 1024u * 1024u) == ErrorCode::Ok &&
                      pressureReg.RecordAlloc(MemoryTag::Asset, UINT64_C(3) * 1024u * 1024u) == ErrorCode::Ok,
              "C23-W10 allocate 7 MiB into Hard pressure");

        MemoryPressureTrimBridge bridge{};
        bridge.trimCoordinator = &trimCoordinator;
        bridge.residencyReport = &residencyReport;
        bridge.telemetry = &bridgeTelemetry;
        bridge.trimTag = MemoryTag::Asset;
        Check(RegisterHostTrimCallback(pressureCtrl, bridge, 10, StringView("HostTrimBridge")) == ErrorCode::Ok,
              "C23-W10 RegisterHostTrimCallback succeeds");

        // Trigger Hard -> Soft pressure transition (7 MiB -> 5 MiB after reclaiming 2 MiB).
        Check(EvaluatePressureAndPublishResidency(pressureCtrl, pressureReg, bridge, passSummary) == ErrorCode::Ok,
              "C23-W10 EvaluatePressureAndPublishResidency succeeds on Hard->Soft transition");
        Check(passSummary.levelBefore == PressureLevel::Hard && passSummary.levelAfter == PressureLevel::Soft &&
                      passSummary.totalReclaimedNowBytes == UINT64_C(2) * 1024u * 1024u &&
                      passSummary.totalRefusedPinnedObjects == 1u &&
                      bridge.pressureTransitionCount == 2u &&
                      bridge.lastObservedLevel == PressureLevel::Soft &&
                      pressureReg.VerifyAllBalances(),
              "C23-W10 Hard->Soft transition reclaims 2 MiB, skips 1 pinned pool, keeps tag balances");

        const SubsystemTelemetrySnapshot bridgeSnap = bridgeTelemetry.CaptureSnapshot();
        Check(bridgeSnap.HasMemoryResidency() && bridgeSnap.memoryResidencySequence == 1u &&
                      bridgeSnap.memoryResidency.totalActiveBytes == residencyReport.GlobalActiveBytes() &&
                      bridgeSnap.memoryResidency.globalPeakBytes == expectedPeakBytes &&
                      bridgeSnap.memoryResidency.globalPeakBytes > bridgeSnap.memoryResidency.totalActiveBytes &&
                      bridgeSnap.memoryResidency.liveAllocCount == 9u &&
                      bridgeSnap.memoryResidency.refusedFreeRetries == 3u &&
                      bridgeSnap.memoryResidency.lastTrimReclaimedBytes == UINT64_C(2) * 1024u * 1024u &&
                      bridgeSnap.memoryResidency.lastTrimSkippedPinnedPools == 1u &&
                      bridgeSnap.memoryResidency.sizeHistogram[0] == 32u &&
                      bridgeSnap.memoryResidency.sizeHistogram[6] == UINT64_C(131072) + UINT64_C(262144) &&
                      bridgeSnap.memoryResidency.sizeHistogram[7] == UINT64_C(512) * 1024u,
              "C23-W10 bridge publishes exact residency histogram, peak, refused retries, and trim metrics");

        MemoryTrimResult differentTrim{};
        differentTrim.skippedPinnedPools = 3u;
        differentTrim.refusedHostReturnRetries = 7u;
        const auto sampled = BuildMemoryResidencyTelemetry(&residencyReport, &differentTrim);
        Check(sampled.refusedFreeRetries == 3u && sampled.lastTrimSkippedPinnedPools == 3u &&
                      sampled.lastTrimReclaimedBytes == 0u &&
                      BuildMemoryResidencyTelemetry(nullptr, &differentTrim).refusedFreeRetries == 7u,
              "C23 preserve cumulative retries and publish exact zero-reclaim trim counts");

        // Free remaining Asset bytes to drop Soft -> Normal and verify transition publishes cleanly.
        Check(pressureReg.RecordFree(MemoryTag::Asset, UINT64_C(1) * 1024u * 1024u) == ErrorCode::Ok &&
                      pressureReg.RecordFree(MemoryTag::Core, UINT64_C(1) * 1024u * 1024u) == ErrorCode::Ok,
              "C23-W10 release bytes back below soft threshold");
        Check(EvaluatePressureAndPublishResidency(pressureCtrl, pressureReg, bridge, passSummary) == ErrorCode::Ok,
              "C23-W10 EvaluatePressureAndPublishResidency succeeds on Soft->Normal transition");
        Check(passSummary.levelBefore == PressureLevel::Normal && passSummary.levelAfter == PressureLevel::Normal &&
                      bridge.pressureTransitionCount == 3u && bridge.lastObservedLevel == PressureLevel::Normal &&
                      bridgeTelemetry.Sequence() == 2u,
              "C23-W10 Soft->Normal transition increments transition count and publishes once");

        Check(trimCoordinator.UnregisterPool(hPinned) && trimCoordinator.UnregisterPool(hCache) &&
                      trimCoordinator.UnregisterPool(hRefused),
              "C23-W10 unregister test trim pools cleanly");
        trimCoordinator.AttachResidencyReport(nullptr);
    }

    // Wave 12: FrameTimingTelemetry & RenderBatchShaderTelemetry direct updates, lossless 64-bit JSON export,
    // ClearSubsystem omission, independent mirror determinism, and zero-alloc hot macro updates.
    {
        Check(!collector.HasFrameTiming() && !collector.HasRenderBatchShader(),
              "C23-W12 frameTiming and renderBatchShader start unpopulated");

        FrameTimingTelemetry ft{};
        ft.p50Us = 16667u;
        ft.p95Us = 18250u;
        ft.p99Us = 24900u;
        ft.maxUs = UINT64_C(9007199254741337); // > 2^53 lossless decimal check
        ft.meanUs = 17120u;
        ft.sampleCount = 120u;
        ft.hitstopActive = true;
        ft.timeScaleMilli = 500u;

        const uint64_t ftSeq = collector.UpdateFrameTiming(ft);
        Check(ftSeq == 1109u && collector.HasFrameTiming() && !collector.HasRenderBatchShader(),
              "C23-W12 UpdateFrameTiming stamps monotonic sequence and sets FrameTiming mask");

        RenderBatchShaderTelemetry rbs{};
        rbs.totalBatches = 18u;
        rbs.mergedDrawCalls = 142u;
        rbs.breaksByTexture = 9u;
        rbs.breaksByPipeline = 3u;
        rbs.breaksByBlend = 4u;
        rbs.breaksByScissorClip = 2u;
        rbs.psoCacheHits = UINT64_C(9007199254742048); // > 2^53 lossless decimal check
        rbs.psoPrewarmHits = 64u;
        rbs.psoColdCompiles = 2u;
        rbs.psoMaxColdCompileUs = 4850u;

        const uint64_t rbsSeq = collector.UpdateRenderBatchShader(rbs);
        Check(rbsSeq == 1110u && collector.HasFrameTiming() && collector.HasRenderBatchShader(),
              "C23-W12 UpdateRenderBatchShader stamps monotonic sequence and sets RenderBatchShader mask");

        const SubsystemTelemetrySnapshot w12Snap = collector.CaptureSnapshot();
        Check(w12Snap.HasFrameTiming() && w12Snap.frameTimingSequence == 1109u &&
                      w12Snap.frameTiming.p50Us == 16667u && w12Snap.frameTiming.p95Us == 18250u &&
                      w12Snap.frameTiming.p99Us == 24900u &&
                      w12Snap.frameTiming.maxUs == UINT64_C(9007199254741337) &&
                      w12Snap.frameTiming.meanUs == 17120u && w12Snap.frameTiming.sampleCount == 120u &&
                      w12Snap.frameTiming.hitstopActive && w12Snap.frameTiming.timeScaleMilli == 500u,
              "C23-W12 CaptureSnapshot preserves all FrameTimingTelemetry fields");
        Check(w12Snap.HasRenderBatchShader() && w12Snap.renderBatchShaderSequence == 1110u &&
                      w12Snap.renderBatchShader.totalBatches == 18u &&
                      w12Snap.renderBatchShader.mergedDrawCalls == 142u &&
                      w12Snap.renderBatchShader.breaksByTexture == 9u &&
                      w12Snap.renderBatchShader.breaksByPipeline == 3u &&
                      w12Snap.renderBatchShader.breaksByBlend == 4u &&
                      w12Snap.renderBatchShader.breaksByScissorClip == 2u &&
                      w12Snap.renderBatchShader.psoCacheHits == UINT64_C(9007199254742048) &&
                      w12Snap.renderBatchShader.psoPrewarmHits == 64u &&
                      w12Snap.renderBatchShader.psoColdCompiles == 2u &&
                      w12Snap.renderBatchShader.psoMaxColdCompileUs == 4850u,
              "C23-W12 CaptureSnapshot preserves all RenderBatchShaderTelemetry fields");

        char w12JsonA[2048]{};
        char w12JsonB[2048]{};
        bool w12TruncA = true;
        bool w12TruncB = true;
        const size_t w12LenA = collector.ExportJson(w12JsonA, sizeof(w12JsonA), &w12TruncA);
        const size_t w12LenB = collector.ExportJson(w12JsonB, sizeof(w12JsonB), &w12TruncB);
        Check(!w12TruncA && !w12TruncB && w12LenA == w12LenB && w12LenA == strlen(w12JsonA) &&
                      memcmp(w12JsonA, w12JsonB, w12LenA + 1u) == 0,
              "C23-W12 ExportJson with frameTiming and renderBatchShader is byte-for-byte deterministic");

        const StringView w12View(w12JsonA, w12LenA);
        Check(ContainsSubstring(w12View, "\"frameTiming\":{\"sequence\":\"1109\"") &&
                      ContainsSubstring(w12View, "\"p50Us\":\"16667\"") &&
                      ContainsSubstring(w12View, "\"p95Us\":\"18250\"") &&
                      ContainsSubstring(w12View, "\"p99Us\":\"24900\"") &&
                      ContainsSubstring(w12View, "\"maxUs\":\"9007199254741337\"") &&
                      ContainsSubstring(w12View, "\"meanUs\":\"17120\"") &&
                      ContainsSubstring(w12View, "\"sampleCount\":120") &&
                      ContainsSubstring(w12View, "\"hitstopActive\":true") &&
                      ContainsSubstring(w12View, "\"timeScaleMilli\":500}"),
              "C23-W12 ExportJson emits canonical frameTiming JSON");
        Check(ContainsSubstring(w12View, "\"renderBatchShader\":{\"sequence\":\"1110\"") &&
                      ContainsSubstring(w12View, "\"totalBatches\":18") &&
                      ContainsSubstring(w12View, "\"mergedDrawCalls\":142") &&
                      ContainsSubstring(w12View, "\"breaksByTexture\":9") &&
                      ContainsSubstring(w12View, "\"breaksByPipeline\":3") &&
                      ContainsSubstring(w12View, "\"breaksByBlend\":4") &&
                      ContainsSubstring(w12View, "\"breaksByScissorClip\":2") &&
                      ContainsSubstring(w12View, "\"psoCacheHits\":\"9007199254742048\"") &&
                      ContainsSubstring(w12View, "\"psoPrewarmHits\":\"64\"") &&
                      ContainsSubstring(w12View, "\"psoColdCompiles\":\"2\"") &&
                      ContainsSubstring(w12View, "\"psoMaxColdCompileUs\":\"4850\"}"),
              "C23-W12 ExportJson emits canonical renderBatchShader JSON");

        // Verify hitstopActive=false serialization and mirror determinism on a fresh pair.
        TelemetryCollector w12MirrorA;
        TelemetryCollector w12MirrorB;
        ft.hitstopActive = false;
        ft.timeScaleMilli = 1000u;
        (void)w12MirrorA.UpdateFrameTiming(ft);
        (void)w12MirrorA.UpdateRenderBatchShader(rbs);
        (void)w12MirrorB.UpdateFrameTiming(ft);
        (void)w12MirrorB.UpdateRenderBatchShader(rbs);
        char mirrorBufA[1024]{};
        char mirrorBufB[1024]{};
        bool mTruncA = true;
        bool mTruncB = true;
        const size_t mLenA = w12MirrorA.ExportJson(mirrorBufA, sizeof(mirrorBufA), &mTruncA);
        const size_t mLenB = w12MirrorB.ExportJson(mirrorBufB, sizeof(mirrorBufB), &mTruncB);
        Check(!mTruncA && !mTruncB && mLenA == mLenB && memcmp(mirrorBufA, mirrorBufB, mLenA + 1u) == 0 &&
                      ContainsSubstring(StringView(mirrorBufA, mLenA), "\"hitstopActive\":false") &&
                      ContainsSubstring(StringView(mirrorBufA, mLenA), "\"timeScaleMilli\":1000"),
              "C23-W12 independent collectors produce byte-identical frameTiming + renderBatchShader JSON");

        // Clearing FrameTiming & RenderBatchShader restores omission of both keys.
        collector.ClearSubsystem(SubsystemTelemetryMask::FrameTiming);
        Check(!collector.HasFrameTiming() && collector.HasRenderBatchShader() && collector.Sequence() == 1111u,
              "C23-W12 ClearSubsystem(FrameTiming) clears only FrameTiming and advances sequence");
        collector.ClearSubsystem(SubsystemTelemetryMask::RenderBatchShader);
        Check(!collector.HasFrameTiming() && !collector.HasRenderBatchShader() && collector.Sequence() == 1112u,
              "C23-W12 ClearSubsystem(RenderBatchShader) clears RenderBatchShader and advances sequence");
        char w12Cleared[2048]{};
        bool w12ClearedTrunc = true;
        const size_t w12ClearedLen = collector.ExportJson(w12Cleared, sizeof(w12Cleared), &w12ClearedTrunc);
        Check(!w12ClearedTrunc &&
                      !ContainsSubstring(StringView(w12Cleared, w12ClearedLen), "\"frameTiming\":") &&
                      !ContainsSubstring(StringView(w12Cleared, w12ClearedLen), "\"renderBatchShader\":"),
              "C23-W12 ExportJson omits frameTiming and renderBatchShader after ClearSubsystem");

        // Hot-path zero-allocation macro updates for FrameTiming and RenderBatchShader.
        for (uint32_t i = 0u; i < 100u; ++i) {
            ft.sampleCount = 1u + i;
            rbs.totalBatches = 10u + i;
            NOVA_TELEMETRY_UPDATE_FRAME_TIMING(collector, ft);
            NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(collector, rbs);
        }
        Check(collector.Sequence() == 1312u && collector.HasFrameTiming() && collector.HasRenderBatchShader(),
              "C23-W12 200 hot-path NOVA_TELEMETRY_UPDATE_FRAME_TIMING/RENDER_BATCH_SHADER updates succeed");
    }

    Check(allocator.TotalAllocationCount() == allocsBefore && allocator.ActiveCount() == activeBefore &&
              allocator.ActiveBytes() == bytesBefore,
          "C23-W3/W10/W12 zero heap allocations across hot-path updates, pressure bridge, snapshots, and JSON export");
#else
    (void)allocator;
    int sideEffects = 0;
    NOVA_TELEMETRY_UPDATE_JOBS(dummyCollector, (++sideEffects, JobPoolTelemetry{}));
    NOVA_TELEMETRY_UPDATE_UI(dummyCollector, (++sideEffects, UiSubsystemTelemetry{}));
    NOVA_TELEMETRY_UPDATE_VFX(dummyCollector, (++sideEffects, VfxSubsystemTelemetry{}));
    NOVA_TELEMETRY_UPDATE_SCRIPTING(dummyCollector, (++sideEffects, ScriptHotReloadTelemetry{}));
    NOVA_TELEMETRY_UPDATE_MEMORY_RESIDENCY(dummyCollector, (++sideEffects, MemoryResidencyTelemetry{}));
    NOVA_TELEMETRY_UPDATE_FRAME_TIMING(dummyCollector, (++sideEffects, FrameTimingTelemetry{}));
    NOVA_TELEMETRY_UPDATE_RENDER_BATCH_SHADER(dummyCollector, (++sideEffects, RenderBatchShaderTelemetry{}));
    Check(sideEffects == 0, "C23-W3/W10/W12 Shipping compiles out all NOVA_TELEMETRY_UPDATE_* macros with zero eval");
#endif
}

struct ReclaimTestState {
    MemoryPressureController* controller = nullptr;
    uint32_t callOrder[4]{};
    uint32_t callCount = 0;
    uint64_t coldCacheBytes = 0;
    uint64_t glyphFreeableBytes = 0;
    uint64_t glyphInFlightGpuBytes = 0;
    uint64_t pinnedSnapshotBytes = 0;
    bool testReentrancy = false;
    ErrorCode reentrancyResult = ErrorCode::Ok;
};

constexpr uint64_t kMiB = UINT64_C(1024) * 1024u;

ReclaimCallbackResult ReclaimColdAssets(void* userData, const ReclaimRequest& req,
                                        MemoryTagRegistry& registry) noexcept {
    ReclaimTestState* st = static_cast<ReclaimTestState*>(userData);
    st->callOrder[st->callCount++] = 1u;
    if (st->testReentrancy && st->controller != nullptr) {
        ReclaimPassSummary nested{};
        st->reentrancyResult = st->controller->EvaluateAndReclaim(registry, nested);
    }
    ReclaimCallbackResult res{};
    res.requestedReleaseBytes = st->coldCacheBytes;
    const uint64_t toFree = (st->coldCacheBytes <= req.targetReleaseBytes) ? st->coldCacheBytes : req.targetReleaseBytes;
    if (toFree > 0 && registry.RecordFree(MemoryTag::Asset, toFree) == ErrorCode::Ok) {
        st->coldCacheBytes -= toFree;
        res.reclaimedNowBytes = toFree;
    }
    res.pendingFenceBytes = 0;
    res.status = ErrorCode::Ok;
    return res;
}

ReclaimCallbackResult ReclaimGlyphAtlas(void* userData, const ReclaimRequest& req,
                                        MemoryTagRegistry& registry) noexcept {
    (void)req;
    ReclaimTestState* st = static_cast<ReclaimTestState*>(userData);
    st->callOrder[st->callCount++] = 2u;
    ReclaimCallbackResult res{};
    res.requestedReleaseBytes = st->glyphFreeableBytes + st->glyphInFlightGpuBytes;
    if (st->glyphFreeableBytes > 0 && registry.RecordFree(MemoryTag::GlyphAtlas, st->glyphFreeableBytes) == ErrorCode::Ok) {
        res.reclaimedNowBytes = st->glyphFreeableBytes;
        st->glyphFreeableBytes = 0;
    }
    // In-flight GPU glyph pages CANNOT be freed early: mark pending fence only!
    if (st->glyphInFlightGpuBytes > 0) {
        (void)registry.MarkPendingFence(MemoryTag::GlyphAtlas, st->glyphInFlightGpuBytes);
        res.pendingFenceBytes = st->glyphInFlightGpuBytes;
    }
    res.status = ErrorCode::Ok;
    return res;
}

ReclaimCallbackResult ReclaimPinnedUiSnapshots(void* userData, const ReclaimRequest& req,
                                               MemoryTagRegistry& registry) noexcept {
    (void)req;
    (void)registry;
    ReclaimTestState* st = static_cast<ReclaimTestState*>(userData);
    st->callOrder[st->callCount++] = 3u;
    // Both old and new UI snapshots are still referenced -> refuse reclaim cleanly!
    ReclaimCallbackResult res{};
    res.requestedReleaseBytes = st->pinnedSnapshotBytes;
    res.reclaimedNowBytes = 0;
    res.pendingFenceBytes = 0;
    res.refusedPinnedObjects = 2u;
    res.status = ErrorCode::Canceled;
    return res;
}

void TestDiag04MemoryAccountingAndReclaim() {
    MemoryTagRegistry reg;

    // Peak separation test: Scene peaks at 6 MiB then frees to 1 MiB; VFX then peaks at 5 MiB.
    // Independent peak sum = 11 MiB, simultaneous global high-water MUST be 6 MiB!
    Check(reg.RecordAlloc(MemoryTag::Scene, 6u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc Scene 6 MiB");
    Check(reg.RecordFree(MemoryTag::Scene, 5u * kMiB) == ErrorCode::Ok, "DIAG-04 free Scene 5 MiB");
    Check(reg.RecordAlloc(MemoryTag::VFX, 5u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc VFX 5 MiB");
    Check(reg.RecordAlloc(MemoryTag::RHI_GPU_Est, 32u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc GPU est 32 MiB");

    const MemoryGlobalSummary peakCheck = reg.GlobalSummary();
    Check(peakCheck.cpuLiveBytes == 6u * kMiB, "DIAG-04 CPU live == 6 MiB (excludes GPU est)");
    Check(peakCheck.cpuHighWaterBytes == 6u * kMiB,
          "DIAG-04 simultaneous global high-water == 6 MiB (not sum of peaks 11 MiB)");
    Check(peakCheck.gpuEstLiveBytes == 32u * kMiB && peakCheck.gpuEstHighWaterBytes == 32u * kMiB,
          "DIAG-04 GPU estimate tracked in separate ledger");
    Check(reg.VerifyAllBalances(), "DIAG-04 all tag balances hold");

    // Reset for Soft/Hard pressure reclaim test.
    reg.Reset();
    Check(reg.RecordAlloc(MemoryTag::Core, 4u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc Core 4 MiB");
    Check(reg.RecordAlloc(MemoryTag::Asset, 3u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc Asset 3 MiB");
    Check(reg.RecordAlloc(MemoryTag::GlyphAtlas, 4u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc GlyphAtlas 4 MiB");
    Check(reg.RecordAlloc(MemoryTag::UI, 4u * kMiB) == ErrorCode::Ok, "DIAG-04 alloc UI pinned 4 MiB");
    Check(reg.RecordAlloc(MemoryTag::Diagnostics, 512u * 1024u) == ErrorCode::Ok,
          "DIAG-04 alloc Diagnostics 512 KiB");
    Check(reg.IsDiagnosticsWithinBudget(), "DIAG-04 Diagnostics self-tag <= 8 MiB");

    // Total CPU live = 15.5 MiB -> Hard pressure (>= 14 MiB Hard, >= 10 MiB Soft).
    MemoryPressureController controller;
    MemoryBudgetConfig cfg{};
    cfg.softThresholdBytes = 10u * kMiB;
    cfg.hardThresholdBytes = 14u * kMiB;
    Check(controller.Configure(cfg) == ErrorCode::Ok, "DIAG-04 configure soft/hard thresholds");
    Check(controller.ClassifyPressure(reg) == PressureLevel::Hard, "DIAG-04 classifies Hard pressure at 15.5 MiB");
    Check(!controller.CanAdmitNonCriticalAllocation(reg, 1u * kMiB),
          "DIAG-04 rejects non-critical load under Hard pressure");

    ReclaimTestState st{};
    st.controller = &controller;
    st.coldCacheBytes = 3u * kMiB;
    st.glyphFreeableBytes = 2u * kMiB;
    st.glyphInFlightGpuBytes = 2u * kMiB;
    st.pinnedSnapshotBytes = 4u * kMiB;
    st.testReentrancy = true;

    // Register intentionally out-of-order to verify priority sort (10 -> 20 -> 30).
    Check(controller.RegisterCallback(MemoryTag::UI, 30, "UISnapshots", &ReclaimPinnedUiSnapshots, &st) == ErrorCode::Ok,
          "DIAG-04 register UI callback prio 30");
    Check(controller.RegisterCallback(MemoryTag::GlyphAtlas, 20, "GlyphAtlas", &ReclaimGlyphAtlas, &st) == ErrorCode::Ok,
          "DIAG-04 register GlyphAtlas callback prio 20");
    Check(controller.RegisterCallback(MemoryTag::Asset, 10, "ColdAssets", &ReclaimColdAssets, &st) == ErrorCode::Ok,
          "DIAG-04 register Asset callback prio 10");

    ReclaimPassSummary summary{};
    Check(controller.EvaluateAndReclaim(reg, summary) == ErrorCode::Ok, "DIAG-04 EvaluateAndReclaim completes");
    Check(st.reentrancyResult == ErrorCode::InvalidState, "DIAG-04 recursive reclaim rejected with InvalidState");
    Check(st.callCount == 3u && st.callOrder[0] == 1u && st.callOrder[1] == 2u && st.callOrder[2] == 3u,
          "DIAG-04 callbacks executed in deterministic priority order");

    // Verify the 3 distinct byte figures across reclaim pass:
    // Asset: req=3MiB, now=3MiB, fence=0
    // Glyph: req=4MiB, now=2MiB, fence=2MiB
    // UI:    req=4MiB, now=0,    fence=0, refused=2
    Check(summary.totalRequestedReleaseBytes == 11u * kMiB, "DIAG-04 total requestedReleaseBytes == 11 MiB");
    Check(summary.totalReclaimedNowBytes == 5u * kMiB, "DIAG-04 total reclaimedNowBytes == 5 MiB");
    Check(summary.totalPendingFenceBytes == 2u * kMiB, "DIAG-04 total pendingFenceBytes == 2 MiB");
    Check(summary.totalRefusedPinnedObjects == 2u && summary.callbacksFailedOrRefused == 1u,
          "DIAG-04 refused pinned snapshots recorded without freeing");

    // After reclaim: live = 15.5 - 5.0 = 10.5 MiB (still includes 2 MiB pending fence + 4 MiB pinned UI).
    Check(summary.cpuLiveAfterBytes == 10u * kMiB + 512u * 1024u, "DIAG-04 live after reclaim == 10.5 MiB");
    Check(summary.cpuPendingFenceAfterBytes == 2u * kMiB, "DIAG-04 pendingFenceBytes still accounted as occupied");
    Check(reg.TagStats(MemoryTag::UI).liveBytes == 4u * kMiB, "DIAG-04 pinned UI snapshots untouched");

    // Cannot free pending-fence bytes directly via RecordFree (must go through OnFenceCompleted).
    Check(reg.RecordFree(MemoryTag::GlyphAtlas, 1u * kMiB) == ErrorCode::InvalidState,
          "DIAG-04 early free of pending-fence bytes rejected");

    // Pending-fence bytes MUST NOT be double-counted as free budget:
    // 10.5 MiB occupied + 4.0 MiB new request = 14.5 MiB > 14 MiB Hard -> REJECTED!
    Check(!controller.CanAdmitNonCriticalAllocation(reg, 4u * kMiB),
          "DIAG-04 pending-fence bytes NOT double-counted as available capacity");

    // Once GPU fence completes, those 2 MiB actually free (10.5 -> 8.5 MiB); now 4 MiB fits (12.5 <= 14 MiB).
    Check(reg.OnFenceCompleted(MemoryTag::GlyphAtlas, 2u * kMiB) == ErrorCode::Ok, "DIAG-04 fence completed frees 2 MiB");
    Check(reg.TagStats(MemoryTag::GlyphAtlas).liveBytes == 0u &&
                  reg.TagStats(MemoryTag::GlyphAtlas).pendingFenceBytes == 0u,
          "DIAG-04 GlyphAtlas pending & live drained cleanly");
    Check(controller.CanAdmitNonCriticalAllocation(reg, 4u * kMiB),
          "DIAG-04 allocation admitted after fence completes");
    Check(reg.VerifyAllBalances(), "DIAG-04 all balances exact after fence release");

    // Reuse the same output once the fence has drained and pressure is normal.
    summary.hardAdmissionRejected = true;
    summary.entries[ReclaimPassSummary::kMaxCallbacks - 1u].status = ErrorCode::InvalidState;
    Check(controller.EvaluateAndReclaim(reg, summary) == ErrorCode::Ok && st.callCount == 3u,
          "DIAG-04 normal pass runs no more callbacks");
    Check(summary.levelBefore == PressureLevel::Normal && summary.levelAfter == PressureLevel::Normal &&
              !summary.hardAdmissionRejected && summary.callbacksInvoked == 0u &&
              summary.callbacksFailedOrRefused == 0u && summary.totalRefusedPinnedObjects == 0u,
          "DIAG-04 normal pass clears hard rejection and callback counts");
    Check(summary.totalRequestedReleaseBytes == 0u && summary.totalReclaimedNowBytes == 0u &&
              summary.totalPendingFenceBytes == 0u && summary.targetReleaseBytes == 0u,
          "DIAG-04 normal pass clears request and release totals");
    for (const auto& entry : summary.entries) {
        Check(entry.tag == MemoryTag::Core && entry.priority == 0 && entry.name[0] == '\0' &&
                  entry.requestedReleaseBytes == 0u && entry.reclaimedNowBytes == 0u && entry.pendingFenceBytes == 0u &&
                  entry.refusedPinnedObjects == 0u && entry.status == ErrorCode::Ok,
              "DIAG-04 unused callback result reset");
    }
    const uint64_t remaining = 8u * kMiB + 512u * 1024u;
    Check(summary.cpuLiveBeforeBytes == remaining && summary.cpuLiveAfterBytes == remaining &&
              summary.cpuPendingFenceBeforeBytes == 0u && summary.cpuPendingFenceAfterBytes == 0u &&
              summary.beforeSnapshot.allBalanced && summary.afterSnapshot.allBalanced &&
              summary.beforeSnapshot.global.diagnosticsWithinBudget &&
              summary.afterSnapshot.global.diagnosticsWithinBudget,
          "DIAG-04 reused snapshots reflect the completed fence");
}

void TestDiag05LogRedactionFailureCaptureAndCrashMarker() {
    // 1. Direct redaction of every secret category.
    const char* rawSecrets =
            "auth=Bearer eyJhbGciOiJIUzI1NiJ9.secretPayload token=tok_live_998877 "
            "password=SuperSecretPass! passwd=\"p@ss with space\" "
            "card=4111-2222-3333-4444 cvv=842 "
            "chat=\"Meet behind tavern at midnight\" "
            "win=C:\\Users\\Alice\\AppData\\Local\\save.dat "
            "mac=/Users/bob/Desktop/private.key "
            "lin=/home/carol/.ssh/id_ed25519 safe_code=OK_42";

    char redactedBuf[1024]{};
    RedactionStats rstats{};
    const size_t written = RedactText(rawSecrets, redactedBuf, sizeof(redactedBuf), &rstats);
    const StringView redactedView(redactedBuf, written);

    Check(rstats.tokensRedacted >= 2u, "DIAG-05 auth tokens redacted");
    Check(rstats.passwordsRedacted >= 2u, "DIAG-05 passwords redacted");
    Check(rstats.paymentsRedacted >= 2u, "DIAG-05 payment credentials redacted");
    Check(rstats.chatsRedacted >= 1u, "DIAG-05 chat payload redacted");
    Check(rstats.pathsRedacted == 3u, "DIAG-05 all 3 personal local paths redacted (Win/macOS/Linux)");

    const char* forbidden[] = {
            "eyJhbGciOiJIUzI1NiJ9", "secretPayload",       "tok_live_998877", "SuperSecretPass!",
            "p@ss with space",      "4111-2222-3333-4444", "842",             "Meet behind tavern",
            "Alice",                "bob/Desktop",         "carol/.ssh",
    };
    for (const char* secret : forbidden) {
        Check(!ContainsSubstring(redactedView, secret), "DIAG-05 secret absent from redacted text");
    }
    Check(ContainsSubstring(redactedView, "safe_code=OK_42"), "DIAG-05 non-sensitive payload preserved");

    // 2. StructuredLogger: duplicate rate limiting + sensitive fields redaction.
    static StructuredLogger logger;
    logger.Reset();
    RateLimitConfig rl{};
    rl.windowMs = 1000u;
    rl.maxDuplicatesPerWindow = 3u;
    logger.ConfigureRateLimit(rl);

    const LogField fields[3] = {
            {"player_chat", "secret player chat text", false},
            {"payment_card", "card=5500-0000-0000-0004 cvv=123", false},
            {"custom_secret", "never_persist_me", true},
    };

    uint32_t emittedInWindow = 0;
    for (uint64_t i = 0; i < 10; ++i) {
        if (logger.Log(LogLevel::Error, "Asset", ErrorCode::IOError, "ui.err.asset_timeout",
                       "Timeout loading C:\\Users\\Alice\\profile.json Bearer jwt_secret_1",
                       Span<const LogField>(fields, 3), 100u + i * 50u, 10u + i, 20u + i)) {
            ++emittedInWindow;
        }
    }
    Check(emittedInWindow == 3u, "DIAG-05 rate limit allows 3 duplicates in window");
    Check(logger.TotalSuppressedDuplicates() == 7u, "DIAG-05 suppresses 7 duplicates in window");

    // Next window emits again and records suppressedSinceLastEmit == 7.
    Check(logger.Log(LogLevel::Error, "Asset", ErrorCode::IOError, "ui.err.asset_timeout",
                     "Timeout loading C:\\Users\\Alice\\profile.json Bearer jwt_secret_1",
                     Span<const LogField>(fields, 3), 1200u, 25u, 40u),
          "DIAG-05 emits after rate-limit window rolls over");
    const Optional<LogRecord> latest = logger.RecordAt(logger.RecordCount() - 1u);
    Check(latest.HasValue() && latest.Value().suppressedSinceLastEmit == 7u,
          "DIAG-05 reports suppressed count on rollover");
    const StringView logLine(latest.HasValue() ? latest.Value().serializedLine : "");
    Check(!ContainsSubstring(logLine, "secret player chat text") && !ContainsSubstring(logLine, "5500-0000") &&
                  !ContainsSubstring(logLine, "never_persist_me") && !ContainsSubstring(logLine, "Alice") &&
                  !ContainsSubstring(logLine, "jwt_secret_1"),
          "DIAG-05 serialized structured log line contains zero sensitive data");
    Check(ContainsSubstring(logLine, "loc=ui.err.asset_timeout"),
          "DIAG-05 error code and localization key separated cleanly");

    // RecordAt snapshot independence (race-free by-value copy) + custom sink + reentrancy + Web dev-console gating.
    {
        struct SinkCapture {
            StructuredLogger* logger = nullptr;
            uint32_t calls = 0u;
            bool reenter = false;
            bool reentrantReadOk = false;
            char lastLine[512]{};
        };
        const auto onSink = [](void* user, const LogRecord& rec) noexcept {
            auto* cap = static_cast<SinkCapture*>(user);
            ++cap->calls;
            memcpy(cap->lastLine, rec.serializedLine, sizeof(cap->lastLine));
            if (cap->reenter && cap->logger != nullptr) {
                cap->reenter = false;
                const Optional<LogRecord> snap = cap->logger->RecordAt(cap->logger->RecordCount() - 1u);
                cap->reentrantReadOk = snap.HasValue() && strcmp(snap.Value().category, rec.category) == 0;
                cap->logger->SetSink(nullptr, nullptr);
            }
        };

        logger.Reset();
        logger.ConfigureRateLimit(RateLimitConfig{1000u, 1u});
        const bool initialWebConsole = logger.IsWebConsoleSinkEnabled();
#if NOVA_DIAG_IS_SHIPPING
        Check(!initialWebConsole, "DIAG-05 Shipping keeps Web dev-console sink disabled");
        logger.SetWebConsoleSinkEnabled(true);
        Check(!logger.IsWebConsoleSinkEnabled(), "DIAG-05 Shipping refuses enabling Web dev-console sink");
#else
#    if defined(__EMSCRIPTEN__)
        Check(initialWebConsole, "DIAG-05 Dev/Debug defaults Web dev-console sink enabled on Emscripten");
#    else
        (void)initialWebConsole;
#    endif
        logger.SetWebConsoleSinkEnabled(false);
        Check(!logger.IsWebConsoleSinkEnabled(), "DIAG-05 Dev/Debug allows disabling Web dev-console sink");
        logger.SetWebConsoleSinkEnabled(true);
        Check(logger.IsWebConsoleSinkEnabled(), "DIAG-05 Dev/Debug allows re-enabling Web dev-console sink");
        logger.SetWebConsoleSinkEnabled(false);
#endif

        SinkCapture sc{};
        sc.logger = &logger;
        sc.reenter = true;
        logger.SetSink(onSink, &sc);
        Check(logger.Log(LogLevel::Warn, "SinkCat", ErrorCode::IOError, "loc.sink",
                         "sink token=SECRET_SINK_999", {}, 100u, 1u, 2u, 3u),
              "DIAG-05 sink first emit succeeds");
        Check(sc.calls == 1u && sc.reentrantReadOk && !ContainsSubstring(StringView(sc.lastLine), "SECRET_SINK_999"),
              "DIAG-05 sink receives redacted record and supports deadlock-free reentrant RecordAt/SetSink");

        // Detached sink is not called again; suppressed duplicates never invoke sink.
        sc.calls = 0u;
        logger.SetSink(onSink, &sc);
        Check(!logger.Log(LogLevel::Warn, "SinkCat", ErrorCode::IOError, "loc.sink",
                          "sink token=SECRET_SINK_999", {}, 150u, 2u, 3u, 3u),
              "DIAG-05 suppressed duplicate rejected");
        Check(sc.calls == 0u, "DIAG-05 suppressed duplicate never invokes sink");

        const Optional<LogRecord> ownedCopy = logger.RecordAt(0u);
        logger.Reset();
        Check(ownedCopy.HasValue() && strcmp(ownedCopy.Value().category, "SinkCat") == 0,
              "DIAG-05 RecordAt returns value snapshot unaffected by subsequent Reset");
        logger.SetSink(nullptr, nullptr);
    }

    // A severity change is a distinct event. Reconfiguration can unblock an event before rollover.
    logger.Reset();
    logger.ConfigureRateLimit(RateLimitConfig{1000u, 1u});
    const auto logRetry = [](LogLevel level, uint64_t now) {
        return logger.Log(level, "Asset", ErrorCode::IOError, "ui.err.asset_timeout", "retry failed", {}, now);
    };
    Check(logRetry(LogLevel::Warn, 1u) && !logRetry(LogLevel::Warn, 2u),
          "DIAG-05 duplicate warning suppressed");
    Check(logRetry(LogLevel::Fatal, 3u) && !logRetry(LogLevel::Fatal, 4u),
          "DIAG-05 warning quota cannot suppress the first fatal error");
    logger.ConfigureRateLimit(RateLimitConfig{1000u, 2u});
    LogRecord retry{};
    Check(logRetry(LogLevel::Warn, 5u) && logger.CopyRecordAt(2u, retry) && retry.suppressedSinceLastEmit == 1u,
          "DIAG-05 raising the quota reports outstanding warning suppressions immediately");
    logger.ConfigureRateLimit(RateLimitConfig{0u, 0u});
    Check(logRetry(LogLevel::Fatal, 6u) && logger.CopyRecordAt(3u, retry) && retry.suppressedSinceLastEmit == 1u,
          "DIAG-05 disabling rate limiting flushes the matching pending count");
    logger.ConfigureRateLimit(RateLimitConfig{1000u, 1u});
    Check(logRetry(LogLevel::Fatal, 7u) && logger.CopyRecordAt(4u, retry) && retry.suppressedSinceLastEmit == 0u &&
                  logger.TotalSuppressedDuplicates() == 2u,
          "DIAG-05 no stale quota or double counting after re-enabling");
    logger.Reset();
    Check(logger.RecordCount() == 0u && logger.TotalSuppressedDuplicates() == 0u && logRetry(LogLevel::Fatal, 0u),
          "DIAG-05 new session starts with clear records, quota and suppression totals");

    // 3. Pre-allocated signal-safe FailureCaptureBuffer (first-error latch + redacted summary).
    static FailureCaptureBuffer capture;
    capture.Reset();
    FailureCaptureInput first{};
    first.errorCode = ErrorCode::DeviceLost;
    first.signalOrExceptionCode = 11;
    first.frameId = 88u;
    first.simTick = 420u;
    first.worldKey = 7u;
    first.memoryHighWaterBytes = 12345678u;
    first.memoryTrusted = true;
    first.diagnosticsSelfBytes = 262144u;
    first.buildId = "nova-m4-0.4.0-abc123";
    first.rawMessage =
            "GPU fault token=tok_crash_777 password=crash_pw card=4111-1111 cvv=999 "
            "chat=\"hello world\" /home/dave/dump.bin";

    Check(capture.CaptureSignalSafe(first), "DIAG-05 first failure capture latches");
    FailureCaptureInput second = first;
    second.errorCode = ErrorCode::OutOfMemory;
    second.simTick = 421u;
    second.memoryTrusted = false;
    Check(!capture.CaptureSignalSafe(second), "DIAG-05 second failure does not overwrite first");
    Check(capture.FirstErrorCode() == ErrorCode::DeviceLost && capture.SimTick() == 420u &&
                  capture.SubsequentAttemptCount() == 1u,
          "DIAG-05 first error code & tick preserved");

    const StringView summary = capture.SerializedSummary();
    char expectedFirstErr[32]{};
    snprintf(expectedFirstErr, sizeof(expectedFirstErr), "first_error=%u",
             static_cast<unsigned>(ErrorCode::DeviceLost));
    Check(ContainsSubstring(summary, expectedFirstErr), "DIAG-05 serialized summary includes first_error");
    Check(ContainsSubstring(summary, "build_id=nova-m4-0.4.0-abc123"), "DIAG-05 summary includes build_id");
    Check(ContainsSubstring(summary, "tick=420") && ContainsSubstring(summary, "world=7"),
          "DIAG-05 summary includes tick and world");
    Check(ContainsSubstring(summary, "mem_high_water=12345678"), "DIAG-05 summary includes memory high-water");
    Check(capture.MemoryTrusted() && ContainsSubstring(summary, "mem_trusted=1"),
          "DIAG-05 memory trust latched with first error");
    Check(!ContainsSubstring(summary, "tok_crash_777") && !ContainsSubstring(summary, "crash_pw") &&
                  !ContainsSubstring(summary, "4111-1111") && !ContainsSubstring(summary, "999") &&
                  !ContainsSubstring(summary, "hello world") && !ContainsSubstring(summary, "/home/dave"),
          "DIAG-05 failure capture serialized output contains ZERO sensitive fields");

    // 4. Residual crash_marker state machine.
    CrashMarkerRecord marker{};
    PlatformExitEvidence noEvidence{};

    // Clean shutdown -> CleanSession.
    CrashMarkerStateMachine::BeginSession(marker, 1u, "nova-m4-0.4.0");
    CrashMarkerStateMachine::EndSessionCleanly(marker, 500u);
    Check(CrashMarkerStateMachine::VerifyIntegrity(marker), "DIAG-05 marker checksum valid");
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, noEvidence) == CrashMarkerOutcome::CleanSession,
          "DIAG-05 clean session classified as CleanSession");

    // Residual marker ALONE -> UnknownInterrupt (NEVER ConfirmedCrash or OsMemoryTermination!).
    CrashMarkerStateMachine::BeginSession(marker, 2u, "nova-m4-0.4.0");
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, noEvidence) == CrashMarkerOutcome::UnknownInterrupt,
          "DIAG-05 residual marker alone classifies as UnknownInterrupt (never OOM/crash)");

    // Corrupted checksum -> UnknownInterrupt.
    CrashMarkerRecord corrupted = marker;
    corrupted.confirmedCrashFlag = 1; // tampered without recomputing checksum
    Check(!CrashMarkerStateMachine::VerifyIntegrity(corrupted), "DIAG-05 corrupted marker detected");
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(corrupted, noEvidence) ==
                  CrashMarkerOutcome::UnknownInterrupt,
          "DIAG-05 corrupted marker safely falls back to UnknownInterrupt");

    // Confirmed crash (handler flag or WASM trap).
    CrashMarkerStateMachine::BeginSession(marker, 3u, "nova-m4-0.4.0");
    CrashMarkerStateMachine::MarkConfirmedCrash(marker, ErrorCode::DeviceLost, 612u);
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, noEvidence) == CrashMarkerOutcome::ConfirmedCrash,
          "DIAG-05 confirmed crash flag classifies as ConfirmedCrash");

    CrashMarkerStateMachine::BeginSession(marker, 4u, "nova-m4-0.4.0");
    PlatformExitEvidence wasmTrap{};
    wasmTrap.hasWasmTrap = true;
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, wasmTrap) == CrashMarkerOutcome::ConfirmedCrash,
          "DIAG-05 WASM trap evidence classifies as ConfirmedCrash");

    // OS memory termination (requires explicit OS OOM evidence).
    PlatformExitEvidence osOom{};
    osOom.osReportedOomKill = true;
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, osOom) == CrashMarkerOutcome::OsMemoryTermination,
          "DIAG-05 OS OOM evidence classifies as OsMemoryTermination");

    // User close (WM_CLOSE / SIGTERM / host quit).
    CrashMarkerStateMachine::BeginSession(marker, 5u, "nova-m4-0.4.0");
    CrashMarkerStateMachine::MarkUserCloseRequested(marker, 700u);
    Check(CrashMarkerStateMachine::ClassifyResidualMarker(marker, noEvidence) == CrashMarkerOutcome::UserClosed,
          "DIAG-05 user close signal classifies as UserClosed");

    // 5. Hardening regressions: multi-pair Cookie, user_payload, JSON-escaped/file:// paths,
    //    URL credentials, bare JWT, embedded NUL, truncation canary, logger ring overwrite count,
    //    FailureCaptureBuffer reset semantics, CrashMarker padding invariance & crash-vs-clean precedence.
    {
        const char* extendedSecrets =
                "Cookie: theme=dark; sid=RAW_SESSION_SECRET_98765; pref=1\n"
                "Set-Cookie: Path=/; session_val=TOP_SECRET_COOKIE; HttpOnly\n"
                "user_payload=\"PRIVATE_USER_PAYLOAD_XYZ\" chat_message=\"SECRET_CHAT_99\" "
                "{\"p\":\"C:\\\\Users\\\\EscapedAlice\\\\AppData\\\\save.dat\"} "
                "url=file:///Users/uri_bob/key.pem file:///home/uri_carol/.ssh/id_ed25519 "
                "conn=https://alice:TopSecretPass99@api.example.com/v1?ok=1 "
                "bare=eyJhbGciOiJIUzI1NiJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c "
                "keep_ok=SAFE_77";
        char extOut[1024]{};
        RedactionStats extStats{};
        const size_t extLen = RedactText(extendedSecrets, extOut, sizeof(extOut), &extStats);
        const StringView extView(extOut, extLen);
        const char* mustAbsent[] = {
                "RAW_SESSION_SECRET_98765",
                "TOP_SECRET_COOKIE",
                "PRIVATE_USER_PAYLOAD_XYZ",
                "SECRET_CHAT_99",
                "EscapedAlice",
                "uri_bob",
                "uri_carol",
                "TopSecretPass99",
                "eyJzdWIi",
                "SflKxwRJSMeKKF2QT4",
        };
        for (const char* s : mustAbsent) {
            Check(!ContainsSubstring(extView, s), "DIAG-05 extended secret absent from redacted output");
        }
        Check(ContainsSubstring(extView, "@api.example.com/v1?ok=1"), "DIAG-05 URL host preserved after cred redact");
        Check(ContainsSubstring(extView, "keep_ok=SAFE_77"), "DIAG-05 trailing safe key preserved");
        Check(extStats.Total() >= 8u, "DIAG-05 extended redaction stats recorded");

        // Embedded NUL sanitization & truncation canary bounds (cap = 0, 1, 2, 16, 64).
        const char withNul[] = {'o', 'k', '\0', 't', 'o', 'k', 'e', 'n', '=', 'S', 'E', 'C', 'R', 'E', 'T', '9', '9'};
        char nulOut[64]{};
        const size_t nulLen = RedactText(StringView(withNul, sizeof(withNul)), nulOut, sizeof(nulOut));
        Check(nulLen == strlen(nulOut), "DIAG-05 embedded NUL sanitized with zero C-string truncation");
        Check(!ContainsSubstring(StringView(nulOut, nulLen), "SECRET99"), "DIAG-05 secret after embedded NUL redacted");

        char canaryBuf[80];
        const size_t caps[] = {0u, 1u, 2u, 16u, 64u};
        for (size_t capSize : caps) {
            memset(canaryBuf, 'K', sizeof(canaryBuf));
            const size_t n = RedactText(extendedSecrets, canaryBuf, capSize);
            if (capSize == 0u) {
                Check(n == 0u && canaryBuf[0] == 'K', "DIAG-05 cap=0 writes zero bytes");
            } else {
                Check(n < capSize && canaryBuf[n] == '\0' && canaryBuf[capSize] == 'K',
                      "DIAG-05 truncation bounded, NUL-terminated, canary intact");
                Check(!ContainsSubstring(StringView(canaryBuf, n), "RAW_SESSION_SECRET_98765"),
                      "DIAG-05 truncated buffer leaks zero secret bytes");
            }
        }

        // StructuredLogger: user_payload field redaction, null Span guard, ring overflow overwritten count.
        logger.Reset();
        logger.ConfigureRateLimit(RateLimitConfig{0u, 0u});
        const LogField payloadFields[2] = {
                {"user_payload", "NEVER_DUMP_USER_PAYLOAD", false},
                {"note\nforged", StringView(withNul, sizeof(withNul)), false},
        };
        Check(logger.Log(LogLevel::Warn, "Net", ErrorCode::IOError, "loc.net", "Cookie: a=1; sid=LEAK_COOKIE_42",
                         Span<const LogField>(payloadFields, 2), 10u, 1u, 1u),
              "DIAG-05 logger emits with user_payload and Cookie");
        LogRecord snapRec{};
        Check(logger.CopyRecordAt(0u, snapRec), "DIAG-05 CopyRecordAt retrieves sanitized record");
        const StringView snapLine(snapRec.serializedLine);
        Check(!ContainsSubstring(snapLine, "NEVER_DUMP_USER_PAYLOAD") && !ContainsSubstring(snapLine, "LEAK_COOKIE_42") &&
                      !ContainsSubstring(snapLine, "SECRET99") && !ContainsSubstring(snapLine, "\n"),
              "DIAG-05 logger sanitized Cookie, user_payload, embedded NUL, and newline key");
        // Null Span fields guard + 49 additional logs -> 50 total, 32 kept, 18 overwritten.
        for (uint32_t i = 0; i < 49u; ++i) {
            Check(logger.Log(LogLevel::Info, "Ring", ErrorCode::Ok, "", "msg", Span<const LogField>(nullptr, 2),
                             100u + i, i, i),
                  "DIAG-05 logger handles null Span fields safely and bounds ring");
        }
        Check(logger.TotalEmitted() == 50u && logger.RecordCount() == StructuredLogger::kMaxRecords &&
                      logger.OverwrittenRecordCount() == 18u,
              "DIAG-05 logger records exact overwritten count (18) on ring saturation");

        // FailureCaptureBuffer: empty getters after Reset, oversized secret redaction.
        capture.Reset();
        Check(!capture.HasCapturedFailure() && capture.SerializedSummary().IsEmpty() &&
                      capture.RedactedMessage().IsEmpty() && capture.FirstErrorCode() == ErrorCode::Ok,
              "DIAG-05 FailureCaptureBuffer getters empty after Reset");
        FailureCaptureInput extCap = first;
        extCap.memoryTrusted = false;
        extCap.rawMessage = extendedSecrets;
        Check(capture.CaptureSignalSafe(extCap), "DIAG-05 FailureCaptureBuffer re-latches after Reset");
        Check(!capture.MemoryTrusted() && ContainsSubstring(capture.SerializedSummary(), "mem_trusted=0") &&
                      capture.MemoryHighWaterBytes() == first.memoryHighWaterBytes,
              "DIAG-05 historical memory peak is explicitly untrusted");
        Check(!ContainsSubstring(capture.SerializedSummary(), "RAW_SESSION_SECRET_98765") &&
                      !ContainsSubstring(capture.SerializedSummary(), "PRIVATE_USER_PAYLOAD_XYZ") &&
                      !ContainsSubstring(capture.SerializedSummary(), "TopSecretPass99"),
              "DIAG-05 FailureCaptureBuffer redacts Cookie/user_payload/URL creds");

        // CrashMarkerRecord: padding byte invariance & ConfirmedCrash cannot be masked by EndSessionCleanly.
        CrashMarkerRecord padA{};
        CrashMarkerRecord padB{};
        memset(static_cast<void*>(&padA), 0xAA, sizeof(padA));
        memset(static_cast<void*>(&padB), 0x55, sizeof(padB));
        CrashMarkerStateMachine::BeginSession(padA, 77u, "nova-pad-test");
        CrashMarkerStateMachine::BeginSession(padB, 77u, "nova-pad-test");
        Check(padA.checksum == padB.checksum && CrashMarkerStateMachine::VerifyIntegrity(padA),
              "DIAG-05 CrashMarker checksum invariant to prior memory contents");
        // Flip padding byte at offset 86 (after uint16_t firstErrorCode at offset 84..85).
        CrashMarkerRecord padDirty = padA;
        reinterpret_cast<unsigned char*>(&padDirty)[86] ^= 0xFFu;
        Check(CrashMarkerStateMachine::VerifyIntegrity(padDirty),
              "DIAG-05 CrashMarker ComputeChecksum ignores uninitialized struct padding bytes");

        CrashMarkerRecord crashThenClean{};
        CrashMarkerStateMachine::BeginSession(crashThenClean, 88u, "nova-crash-clean");
        CrashMarkerStateMachine::MarkConfirmedCrash(crashThenClean, ErrorCode::DeviceLost, 900u);
        CrashMarkerStateMachine::EndSessionCleanly(crashThenClean, 901u);
        Check(CrashMarkerStateMachine::VerifyIntegrity(crashThenClean),
              "DIAG-05 CrashMarker integrity preserved after crash+clean");
        Check(CrashMarkerStateMachine::ClassifyResidualMarker(crashThenClean, noEvidence) ==
                      CrashMarkerOutcome::ConfirmedCrash,
              "DIAG-05 EndSessionCleanly never masks an already ConfirmedCrash");

        // 6. C23-01 Identity validation, lossless dual-uint32 64-bit sessionId, strict buildId bounds,
        //    marker integrity breakdown, 33rd log wrap, Warn-quota vs Fatal & FailureCaptureBuffer,
        //    worldKey separation, and redact-before-truncate boundary guard.
        const uint64_t hiSessionId = UINT64_C(0xF123456789ABCDEF);
        const SessionIdParts parts = SplitSessionId64(hiSessionId);
        Check(parts.low == 0x89ABCDEFu && parts.high == 0xF1234567u &&
                      CombineSessionId64(parts.low, parts.high) == hiSessionId,
              "C23-01 SplitSessionId64/CombineSessionId64 lossless round-trip above 2^53");
        Check(!IsValidSessionId(0u) && IsValidSessionId(hiSessionId), "C23-01 zero sessionId rejected");

        char exact63[64]{};
        memset(exact63, 'b', 63u);
        exact63[63] = '\0';
        char over64[65]{};
        memset(over64, 'c', 64u);
        over64[64] = '\0';
        const char embeddedNulBuild[] = {'b', 'l', 'd', '\0', '1'};
        Check(IsValidBuildId(StringView(exact63, 63u)), "C23-01 63-byte buildId accepted");
        Check(!IsValidBuildId(StringView()), "C23-01 empty buildId rejected");
        Check(!IsValidBuildId(StringView(over64, 64u)), "C23-01 64-byte buildId rejected without truncation");
        Check(!IsValidBuildId(StringView(embeddedNulBuild, sizeof(embeddedNulBuild))),
              "C23-01 buildId with embedded NUL rejected");
        Check(!IsValidBuildId("build\nforged"), "C23-01 buildId with newline rejected");
        Check(ValidateSessionIdentity(SessionIdentity{"game_alpha", StringView(exact63, 63u), hiSessionId}) ==
                      ErrorCode::Ok,
              "C23-01 valid SessionIdentity accepted");
        Check(ValidateSessionIdentity(SessionIdentity{"", "nova-1", hiSessionId}) == ErrorCode::InvalidArgument &&
                      ValidateSessionIdentity(SessionIdentity{"game_alpha", StringView(over64, 64u), hiSessionId}) ==
                              ErrorCode::InvalidArgument &&
                      ValidateSessionIdentity(SessionIdentity{"game_alpha", "nova-1", 0u}) ==
                              ErrorCode::InvalidArgument,
              "C23-01 invalid SessionIdentity rejected");

        CrashMarkerRecord badMarker{};
        Check(CrashMarkerStateMachine::TryBeginSession(badMarker, 0u, "nova-1") == ErrorCode::InvalidArgument &&
                      !CrashMarkerStateMachine::VerifyIntegrity(badMarker),
              "C23-01 TryBeginSession rejects sessionId==0 and leaves record invalid");
        Check(CrashMarkerStateMachine::TryBeginSession(badMarker, hiSessionId, StringView(over64, 64u)) ==
                              ErrorCode::InvalidArgument &&
                      !CrashMarkerStateMachine::VerifyIntegrity(badMarker),
              "C23-01 TryBeginSession rejects >63B buildId without silently truncating");
        Check(CrashMarkerStateMachine::TryBeginSession(badMarker, hiSessionId,
                                                       StringView(embeddedNulBuild, sizeof(embeddedNulBuild))) ==
                              ErrorCode::InvalidArgument &&
                      !CrashMarkerStateMachine::VerifyIntegrity(badMarker),
              "C23-01 TryBeginSession rejects embedded-NUL buildId");
        // Calling MarkConfirmedCrash / EndSessionCleanly on an invalid marker MUST NOT forge a valid checksum.
        CrashMarkerStateMachine::MarkConfirmedCrash(badMarker, ErrorCode::DeviceLost, 10u);
        CrashMarkerStateMachine::EndSessionCleanly(badMarker, 11u);
        Check(!CrashMarkerStateMachine::VerifyIntegrity(badMarker),
              "C23-01 mutators cannot forge validity onto an invalid CrashMarkerRecord");

        // InspectIntegrity catches forged-checksum invalid identity/flags records.
        CrashMarkerRecord valid63{};
        Check(CrashMarkerStateMachine::TryBeginSession(valid63, hiSessionId, StringView(exact63, 63u)) ==
                              ErrorCode::Ok &&
                      CrashMarkerStateMachine::InspectIntegrity(valid63) == CrashMarkerIntegrityStatus::Valid,
              "C23-01 TryBeginSession accepts exact 63-byte buildId + full 64-bit sessionId");
        {
            CrashMarkerRecord forgedZeroSid = valid63;
            forgedZeroSid.sessionId = 0u;
            forgedZeroSid.checksum = CrashMarkerStateMachine::ComputeChecksum(forgedZeroSid);
            Check(CrashMarkerStateMachine::InspectIntegrity(forgedZeroSid) ==
                          CrashMarkerIntegrityStatus::InvalidSessionId &&
                          !CrashMarkerStateMachine::VerifyIntegrity(forgedZeroSid),
                  "C23-01 forged-checksum sessionId==0 rejected as InvalidSessionId");

            CrashMarkerRecord forgedBadBuild = valid63;
            memset(forgedBadBuild.buildId, 'X', sizeof(forgedBadBuild.buildId)); // missing NUL terminator
            forgedBadBuild.checksum = CrashMarkerStateMachine::ComputeChecksum(forgedBadBuild);
            Check(CrashMarkerStateMachine::InspectIntegrity(forgedBadBuild) ==
                          CrashMarkerIntegrityStatus::InvalidBuildId,
                  "C23-01 non-NUL-terminated buildId rejected as InvalidBuildId");

            CrashMarkerRecord forgedTrail = valid63;
            forgedTrail.buildId[4] = '\0';
            forgedTrail.buildId[5] = 'Z'; // non-zero trailing garbage after NUL
            forgedTrail.checksum = CrashMarkerStateMachine::ComputeChecksum(forgedTrail);
            Check(CrashMarkerStateMachine::InspectIntegrity(forgedTrail) ==
                          CrashMarkerIntegrityStatus::InvalidBuildId,
                  "C23-01 trailing non-zero garbage after buildId NUL rejected");

            CrashMarkerRecord forgedFlags = valid63;
            forgedFlags.active = 1u;
            forgedFlags.cleanShutdown = 1u;
            forgedFlags.checksum = CrashMarkerStateMachine::ComputeChecksum(forgedFlags);
            Check(CrashMarkerStateMachine::InspectIntegrity(forgedFlags) ==
                          CrashMarkerIntegrityStatus::InvalidFlags,
                  "C23-01 contradictory active+cleanShutdown flags rejected as InvalidFlags");
        }

        // Default quota (3 / 1000ms): Warn hits quota -> Fatal with SAME template still emitted AND
        // FailureCaptureBuffer unaffected; worldKey recorded separately; exact 33rd log wraps ring.
        logger.Reset();
        logger.ConfigureRateLimit(RateLimitConfig{1000u, 3u});
        for (uint32_t i = 0u; i < 4u; ++i) {
            const bool ok = logger.Log(LogLevel::Warn, "Render", ErrorCode::DeviceLost, "loc.gpu.warn",
                                       "gpu_retry_template", {}, 5000u + i * 50u, 100u + i, 200u, 777u);
            Check(ok == (i < 3u), "C23-01 Warn emits 3 times then suppresses 4th within 1000ms");
        }
        Check(logger.Log(LogLevel::Fatal, "Render", ErrorCode::DeviceLost, "loc.gpu.fatal", "gpu_retry_template", {},
                         5200u, 104u, 200u, 777u),
              "C23-01 Fatal with same template as rate-limited Warn is still emitted");
        LogRecord fatalRec{};
        Check(logger.CopyRecordAt(3u, fatalRec) && fatalRec.level == LogLevel::Fatal && fatalRec.frameId == 104u &&
                      fatalRec.simTick == 200u && fatalRec.worldKey == 777u &&
                      ContainsSubstring(StringView(fatalRec.serializedLine), "frame=104 tick=200 world=777"),
              "C23-01 LogRecord separates frameId, simTick, and worldKey independently");

        // Exact 33rd log check (currently 4 records emitted; add 28 distinct -> 32, 0 overwrites; 33rd -> 1 overwrite).
        for (uint32_t i = 4u; i < 32u; ++i) {
            char cat[16]{};
            snprintf(cat, sizeof(cat), "Wrap_%02u", static_cast<unsigned>(i));
            Check(logger.Log(LogLevel::Info, cat, ErrorCode::Ok, "", "fill", {}, 6000u + i, i, i, 888u),
                  "C23-01 fill ring up to 32 records");
        }
        Check(logger.RecordCount() == 32u && logger.OverwrittenRecordCount() == 0u,
              "C23-01 32nd log has 0 overwrites");
        Check(logger.Log(LogLevel::Info, "Wrap_32", ErrorCode::Ok, "", "overflow33", {}, 7000u, 33u, 33u, 999u),
              "C23-01 33rd log accepted with oldest eviction");
        LogRecord newest33{};
        Check(logger.RecordCount() == 32u && logger.OverwrittenRecordCount() == 1u &&
                      logger.CopyRecordAt(31u, newest33) && newest33.worldKey == 999u &&
                      strcmp(newest33.category, "Wrap_32") == 0,
              "C23-01 33rd log increments OverwrittenRecordCount==1 and keeps newest via CopyRecordAt");

        // FailureCaptureBuffer redact-before-truncate boundary test (secret straddling byte 511 limit).
        capture.Reset();
        char boundaryMsg[640]{};
        memset(boundaryMsg, 'p', 495u);
        memcpy(boundaryMsg + 495u, " token=BOUNDARY_SECRET_99999 C:\\Users\\BoundaryAlice\\k.pem", 56u);
        boundaryMsg[495u + 56u] = '\0';
        FailureCaptureInput boundaryCap = first;
        boundaryCap.rawMessage = StringView(boundaryMsg, 495u + 56u);
        Check(capture.CaptureSignalSafe(boundaryCap), "C23-01 boundary redact-before-truncate latches");
        Check(capture.RedactedMessage().Size() < FailureCaptureBuffer::kRedactedMessageCapacity &&
                      capture.SerializedSummary().Size() < FailureCaptureBuffer::kSerializedSummaryCapacity,
              "C23-01 message < 512B and summary < 1536B with NUL terminator");
        Check(!ContainsSubstring(capture.RedactedMessage(), "BOUNDARY_SECRET") &&
                      !ContainsSubstring(capture.RedactedMessage(), "BoundaryAlice") &&
                      !ContainsSubstring(capture.SerializedSummary(), "BOUNDARY_SECRET") &&
                      !ContainsSubstring(capture.SerializedSummary(), "BoundaryAlice") &&
                      capture.LastRedactionStats().tokensRedacted >= 1u &&
                      capture.LastRedactionStats().pathsRedacted >= 1u,
              "C23-01 secret straddling 511B truncation boundary redacted before truncation with zero leak");
    }
}

} // namespace

int main() {
    HeapAllocator allocator;
    MemoryTagRegistry memRegistry;

    TestDiag01ProfileAndAssertions();
    TestDiag02DebugDraw(allocator, memRegistry);
    TestDiag03TelemetryAndGpuCorrelation();
    TestWave3SubsystemTelemetry(allocator);
#if NOVA_DIAG_ENABLE_HEAVY_TRACE
    TestFrameProfiler();
#endif
    TestDiag04MemoryAccountingAndReclaim();
    TestDiag05LogRedactionFailureCaptureAndCrashMarker();

    const uint64_t leaks = allocator.ActiveCount() + allocator.ActiveBytes() + allocator.InvalidDeallocationCount() +
                           allocator.CrossContextDeallocationCount();
    Check(leaks == 0u, "GLOBAL zero allocator leaks");

    printf("NOVA_DIAGNOSTICS_TESTS profile=%s groups=5 checks=%d failures=%d leaks=%llu\n",
           BuildProfileName(CurrentBuildProfile()), g_checks, g_failures, static_cast<unsigned long long>(leaks));
    return (g_failures == 0 && leaks == 0u) ? 0 : 1;
}
