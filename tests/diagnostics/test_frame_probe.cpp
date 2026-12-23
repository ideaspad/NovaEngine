// C23-01: real development Runtime2D and Probe, deterministic CPU clock, synthetic GPU query.
#include <atomic>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "runtime_app.hpp"

namespace {
using namespace nova;
using namespace nova::runtime2d;
using namespace nova::rhi;

#define REQUIRE(expr) do { if (!(expr)) { printf("C23 FAIL line %d: %s\n", __LINE__, #expr); return false; } } while (0)

struct Sim final : IGameSimulation {
    Result<void> OnReset(WorldSnapshotData& state, uint32_t level, StringView) noexcept override {
        state.levelId = level ? level : 1u;
        state.actorCount = 1u;
        ActorState2D& a = state.actors[0];
        a.uuidHigh = 23u;
        a.uuidLow = 1u;
        a.width = a.height = 8.f;
        a.x = a.y = 32.f;
        a.active = true;
        return Result<void>::Success();
    }
    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput&, const ScriptTickOutput*) noexcept override {
        ++state.score;
        return Result<void>::Success();
    }
};

bool Run(AllocatorContext alloc) {
    DeviceDesc desc{};
    desc.backend = BackendType::Null;
    auto device = NullDevice::Create(alloc, desc);
    auto replacement = NullDevice::Create(alloc, desc);
    REQUIRE(device.IsOk() && replacement.IsOk());
    auto* dev = device.Value().Get();
    Sim sim;
    std::atomic<uint64_t> clock{1000};
    Runtime2DConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev;
    cfg.simulation = &sim;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::CustomSimulation;
    cfg.simulationModeExplicit = true;
    cfg.buildId = StringView("r2d-dev-c23");
    cfg.gameId = StringView("c23_frame_probe");
    cfg.sessionId = UINT64_C(0xC230000000000001);
    cfg.requireExplicitSessionIdentity = true;
    cfg.enableUi = false;
    cfg.headless = false;
    bool reject = false;
    cfg.postUpdatePluginContext = &reject;
    cfg.postUpdatePluginHook = [](void* context, uint64_t) noexcept -> Result<void> {
        if (*static_cast<bool*>(context)) {
            return Result<void>::Failure(Error{ErrorCode::InternalError, "C23", "reject input candidate"});
        }
        return Result<void>::Success();
    };
    cfg.monotonicClockContext = &clock;
    cfg.monotonicClockNs = [](void* p) noexcept -> uint64_t {
        return static_cast<std::atomic<uint64_t>*>(p)->fetch_add(1000u, std::memory_order_relaxed);
    };

    // A session ID and device may both be reused when a host recreates its app.
    // Old callbacks must not consume a current query with otherwise identical identity.
    {
        Runtime2DApp reused;
        diag::FrameIdentity prior{};
        const uint64_t session = cfg.sessionId;
        for (unsigned i = 0; i < 3; ++i) {
            cfg.sessionId = i == 2 ? session + 1u : session;
            REQUIRE(reused.Initialize(cfg).IsOk() && reused.EnableDevObservation(23u).IsOk());
            REQUIRE(reused.AdvanceFrame(1.0 / 30.0).IsOk());
            dev->CompleteAllSubmissions();
            auto* current = reused.DevFrameProfiler();
            REQUIRE(current && current->SubmitGpuPass(7, "session") == ErrorCode::Ok);
            const auto now = current->Latest();
            if (i != 0u) {
                REQUIRE(now.deviceGeneration == prior.deviceGeneration && now.presentedFrame == prior.presentedFrame &&
                        now.worldKey == prior.worldKey && now.simTick == prior.simTick);
                diag::GpuReadbackResult result{};
                result.queryId = 7;
                result.endTicks = 7654321;
                REQUIRE(current->CompleteGpuPass(prior, result) == ErrorCode::StaleLease);
                REQUIRE(current->Gpu().PendingCount() == 1u && !current->GpuSubmission().attempt);
                result.endTicks = 0;
                REQUIRE(current->CompleteGpuPass(now, result) == ErrorCode::Ok);
                REQUIRE(current->CompleteGpuPass(now, result) == ErrorCode::NotFound);
                const auto metric = current->Metrics().QueryMetric(diag::FrameProfiler::GpuPassMs);
                REQUIRE(metric.IsAvailable() && metric.value == 0.0);
            }
            prior = now;
            reused.Shutdown();
        }
        cfg.sessionId = session;
    }

    Runtime2DApp app;
    REQUIRE(app.DevFrameProfiler() == nullptr && app.Initialize(cfg).IsOk());
    REQUIRE(app.InspectDevSceneJson().IsErr());
    REQUIRE(app.EnableDevObservation(23u).IsOk());
    REQUIRE(app.AdvanceFrame(1.0 / 30.0).IsOk());
    dev->CompleteAllSubmissions();
    auto* p = app.DevFrameProfiler();
    using Profiler = diag::FrameProfiler;
    REQUIRE(p && p->Latest().presentedFrame == app.PresentFrameId() && p->Latest().presentedFrame != 0);
    REQUIRE(p->Latest().worldKey == app.ActiveWorldKey());
    REQUIRE(p->Metrics().QueryMetric(Profiler::SimulateMs).IsAvailable());
    REQUIRE(p->Metrics().QueryMetric(Profiler::RenderMs).IsAvailable());
    REQUIRE(p->Metrics().QueryMetric(Profiler::ExtractMs).IsAvailable());
    const auto originating = p->Latest();
    {
        const uint64_t hash = app.ComputeWorldStateHash();
        auto observed = app.InspectDevSceneJson();
        REQUIRE(observed.IsOk());
        const char* json = observed.Value().Data();
        REQUIRE(strstr(json, "\"input\":null"));
        REQUIRE(strstr(json, "\"entitiesComplete\":true"));
        REQUIRE(strstr(json, "\"entities\":[{"));
        REQUIRE(strstr(json, "\"cpuFrame\":{"));
        REQUIRE(strstr(json, "cpu.simulate_ms"));
        REQUIRE(strstr(json, "gpu.pass_ms"));
        REQUIRE(strstr(json, "UnsupportedBackend"));
        REQUIRE(app.ComputeWorldStateHash() == hash);
    }
    REQUIRE(p->SubmitGpuPass(7, "synthetic_test") == ErrorCode::Ok);
    REQUIRE(app.AdvanceFrame(1.0 / 30.0).IsOk());
    dev->CompleteAllSubmissions();
    diag::GpuReadbackResult readback{};
    readback.queryId = 7;
    readback.endTicks = 2000000;
    REQUIRE(p->CompleteGpuPass(p->Latest(), readback) == ErrorCode::StaleLease);
    REQUIRE(p->CompleteGpuPass(originating, readback) == ErrorCode::Ok);
    REQUIRE(p->GpuSubmission().attempt == originating.attempt && p->LatestGpuPass().readbackLatencyFrames == 1);
    {
        auto observed = app.InspectDevSceneJson();
        REQUIRE(observed.IsOk() && strstr(observed.Value().Data(), "\"gpuSubmission\":{") &&
                strstr(observed.Value().Data(), "synthetic_test"));
    }
    // Re-rendering one simulation tick does not remeasure AdvanceFrame.
    {
        const uint64_t oldFrame = app.PresentFrameId();
        const uint64_t tick = app.Snapshot().simTick;
        REQUIRE(app.RenderFrame().IsOk());
        dev->CompleteAllSubmissions();
        REQUIRE(app.PresentFrameId() > oldFrame && app.Snapshot().simTick == tick);
        const auto redrawn = app.InspectDevSceneJson();
        REQUIRE(redrawn.IsOk());
        REQUIRE(strstr(redrawn.Value().Data(), "\"cpuFrameMs\":null"));
        const char* diagJson = strstr(redrawn.Value().Data(), "\"diagnostics\":{");
        REQUIRE(diagJson);
        const char* frameKey = strstr(diagJson, "\"frameId\":");
        char expected[64]{};
        if (app.LastSubmissionToken().IsValid()) {
            snprintf(expected, sizeof(expected), "\"frameId\":\"%" PRIu64 "\"", app.PresentFrameId());
        } else {
            snprintf(expected, sizeof(expected), "\"frameId\":null");
        }
        REQUIRE(frameKey && strstr(frameKey, expected) == frameKey);
        REQUIRE(p->Latest().presentedFrame == oldFrame);
    }
    // The scene query is live. A pending host event must never advance the committed watermark.
    const auto advanceInput = [&](uint32_t steps) {
        const auto result = app.StepFixedTicks(steps);
        dev->CompleteAllSubmissions();
        return result;
    };
    const auto observedRaw = [&](uint64_t sequence) {
        const uint64_t hash = app.ComputeWorldStateHash();
        const auto scene = app.InspectDevSceneJson();
        if (!scene || app.ComputeWorldStateHash() != hash) return false;
        const char* key = strstr(scene.Value().Data(), "\"committedRawSequence\":");
        if (sequence == 0u) return key == nullptr;
        char expected[64];
        snprintf(expected, sizeof(expected), "\"committedRawSequence\":\"%" PRIu64 "\"", sequence);
        if (!key || strstr(key, expected) != key) printf("expected %s actual %.42s\n", expected, key ? key : "<none>");
        return key && strstr(key, expected) == key;
    };
    uint64_t presentedRaw = UINT64_MAX;
    REQUIRE(app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == 0u);
    REQUIRE(observedRaw(0u));
    REQUIRE(app.FeedKey(KeyJ, true, false, 10000u).IsOk() && observedRaw(0u));
    REQUIRE(app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == 0u);
    reject = true;
    REQUIRE(advanceInput(1u).IsErr() && observedRaw(0u));
    REQUIRE(app.FeedKey(KeyJ, false, false, 20000u).IsOk());
    REQUIRE(advanceInput(1u).IsErr() && observedRaw(0u));
    reject = false;
    const uint64_t beforeRetry = app.PresentFrameId();
    REQUIRE(advanceInput(1u).IsOk());
    const auto* frame = app.Input()->LastFrame();
    REQUIRE(frame && frame->Edges().Size() == 1u && frame->Edges()[0].kind == input::EdgeKind::Press);
    const uint64_t down = frame->Edges()[0].sequence;
    REQUIRE(down && observedRaw(down));
    // A fixed step can itself publish on a default target. Otherwise the old frame cannot certify this input.
    if (app.PresentFrameId() == beforeRetry) {
        REQUIRE(!app.QueryPresentedRawInputSequence(presentedRaw));
    } else {
        REQUIRE(app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == down);
    }
    REQUIRE(app.RenderFrame().IsOk());
    dev->CompleteAllSubmissions();
    REQUIRE(app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == down);
    REQUIRE(advanceInput(1u).IsOk());
    frame = app.Input()->LastFrame();
    REQUIRE(frame && frame->Edges().Size() == 1u && frame->Edges()[0].kind == input::EdgeKind::Release);
    const uint64_t up = frame->Edges()[0].sequence;
    REQUIRE(up > down && observedRaw(up));
    REQUIRE(advanceInput(2u).IsOk() && app.Input()->LastFrame()->Edges().IsEmpty() && observedRaw(up));
    REQUIRE(app.FeedKey(KeyJ, true, false, 30000u).IsOk());
    reject = true;
    REQUIRE(advanceInput(1u).IsErr() && observedRaw(up));
    reject = false;
    app.SetPaused(true);
    REQUIRE(observedRaw(up));
    REQUIRE(app.FeedKey(KeyK, true, false, 31000u).IsOk());
    REQUIRE(app.FeedKey(KeyK, false, false, 32000u).IsOk());
    REQUIRE(observedRaw(up));
    app.SetPaused(false);
    REQUIRE(advanceInput(1u).IsOk());
    REQUIRE(observedRaw(up));
    // A rejected extraction cannot certify the new committed step against
    // the prior image, even when neither step receives another raw event.
    const auto beforeMissingImage = app.PresentFrameId();
    const auto beforeMissingTick = app.Snapshot().simTick;
    app.SetExtractFaultForTest(true);
    REQUIRE(advanceInput(1u).IsErr());
    REQUIRE(app.Snapshot().simTick == beforeMissingTick + 1u && app.PresentFrameId() == beforeMissingImage);
    REQUIRE(!app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == 0u);
    app.ClearLastError();
    REQUIRE(app.RenderFrame().IsOk());
    dev->CompleteAllSubmissions();
    REQUIRE(app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == up);
    REQUIRE(app.Restart().IsOk() && observedRaw(0u));
    REQUIRE(!app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == 0u);
    REQUIRE(app.RenderFrame().IsOk());
    dev->CompleteAllSubmissions();
    REQUIRE(app.QueryPresentedRawInputSequence(presentedRaw) && presentedRaw == 0u);
    REQUIRE(app.FeedKey(KeyK, true, false, 40000u).IsOk());
    reject = true;
    REQUIRE(advanceInput(1u).IsErr() && observedRaw(0u));
    reject = false;
    REQUIRE(p->SubmitGpuPass(7, "pending") == ErrorCode::Ok);
    dev->SimulateDeviceLost(ErrorCode::DeviceLost);
    app.OnDeviceLost();
    REQUIRE(!app.QueryPresentedRawInputSequence(presentedRaw));
    REQUIRE(p->Metrics().QueryMetric(Profiler::GpuPassMs).reason == diag::UnavailableReason::DeviceLost);
    REQUIRE(app.RebindDevice(replacement.Value().Get()).IsOk());
    REQUIRE(app.AdvanceFrame(1.0 / 30.0).IsOk());
    replacement.Value()->CompleteAllSubmissions();
    REQUIRE(observedRaw(0u));
    REQUIRE(p->CompleteGpuPass(originating, readback) == ErrorCode::StaleLease);
    REQUIRE(p->Metrics().QueryMetric(Profiler::GpuPassMs).reason == diag::UnavailableReason::UnsupportedBackend);
    REQUIRE(p->WriteFailures() == 0);
    auto kept = app.InspectDevSceneJson();
    REQUIRE(kept.IsOk());
    app.DisableDevObservation();
    REQUIRE(app.InspectDevSceneJson().IsErr());
    app.Shutdown();
    REQUIRE(strstr(kept.Value().Data(), "cpu.extract_ms"));
    REQUIRE(app.DevFrameProfiler() == nullptr);
    return true;
}
} // namespace

int main() {
    nova::HeapAllocator heap;
    if (!Run(heap.Context()) || heap.ActiveCount() || heap.ActiveBytes() || heap.InvalidDeallocationCount()) {
        return 1;
    }
    printf("C23 PASS Runtime2D Probe CPU, synthetic delayed GPU, device replacement, teardown\n");
    return 0;
}
