// End-to-end native Runtime2D multi-thread parity, worker-thread policy/reconfiguration,
// mid-flight cancel/rollback, and world-switch stale-ticket rejection test (C03 / C22).
// Strictly zero-STL (ADR-0012): uses only Foundation types and allowed low-level headers.

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "backends/null/null_device.hpp"
#include "jobs.hpp"
#include "runtime_app.hpp"

namespace {

using namespace nova;
using namespace nova::runtime2d;

#define RTMT_CHECK(expr)                                                                                               \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "RTMT_FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                                       \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

[[nodiscard]] uint32_t FloatBits(float v) noexcept {
    if (v == 0.0f) {
        return 0u;
    }
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return bits;
}

[[nodiscard]] bool TransformCandidateEqual(const ActorTransformCandidate& a, const ActorTransformCandidate& b) noexcept {
    return a.entityHandle == b.entityHandle && a.actorIndex == b.actorIndex && a.active == b.active &&
           a.boundsHash == b.boundsHash && FloatBits(a.width) == FloatBits(b.width) &&
           FloatBits(a.height) == FloatBits(b.height) &&
           FloatBits(a.resolvedWorld.m00) == FloatBits(b.resolvedWorld.m00) &&
           FloatBits(a.resolvedWorld.m01) == FloatBits(b.resolvedWorld.m01) &&
           FloatBits(a.resolvedWorld.m02) == FloatBits(b.resolvedWorld.m02) &&
           FloatBits(a.resolvedWorld.m10) == FloatBits(b.resolvedWorld.m10) &&
           FloatBits(a.resolvedWorld.m11) == FloatBits(b.resolvedWorld.m11) &&
           FloatBits(a.resolvedWorld.m12) == FloatBits(b.resolvedWorld.m12) &&
           FloatBits(a.worldBounds.position.x) == FloatBits(b.worldBounds.position.x) &&
           FloatBits(a.worldBounds.position.y) == FloatBits(b.worldBounds.position.y) &&
           FloatBits(a.worldBounds.size.x) == FloatBits(b.worldBounds.size.x) &&
           FloatBits(a.worldBounds.size.y) == FloatBits(b.worldBounds.size.y);
}

[[nodiscard]] bool VisibilityResultEqual(const ActorVisibilityResult& a, const ActorVisibilityResult& b) noexcept {
    return a.actorIndex == b.actorIndex && a.boundsHash == b.boundsHash && a.active == b.active &&
           a.visible == b.visible && FloatBits(a.worldBounds.position.x) == FloatBits(b.worldBounds.position.x) &&
           FloatBits(a.worldBounds.position.y) == FloatBits(b.worldBounds.position.y) &&
           FloatBits(a.worldBounds.size.x) == FloatBits(b.worldBounds.size.x) &&
           FloatBits(a.worldBounds.size.y) == FloatBits(b.worldBounds.size.y);
}

[[nodiscard]] Result<Unique<rhi::NullDevice>> MakeNullDevice(AllocatorContext alloc) noexcept {
    rhi::DeviceDesc desc{};
    desc.backend = rhi::BackendType::Null;
    desc.uploadRingBytes = 4u * 1024u * 1024u;
    return rhi::NullDevice::Create(alloc, desc);
}

// Deterministic multi-actor simulation (60 actors: on-screen, edge-crossing, rotating, parent-child, off-screen culled).
class ParityArenaSimulation final : public IGameSimulation {
public:
    static constexpr uint32_t kActorCount = 60u;

    Result<void> OnReset(WorldSnapshotData& state, uint32_t levelId, StringView sceneName) noexcept override {
        state.levelId = levelId == 0u ? 1u : levelId;
        const size_t snLen = sceneName.Size() < sizeof(state.sceneName) - 1u ? sceneName.Size() : sizeof(state.sceneName) - 1u;
        if (snLen > 0u && sceneName.Data() != nullptr) {
            memcpy(state.sceneName, sceneName.Data(), snLen);
        }
        state.sceneName[snLen] = '\0';
        state.simTick = 0u;
        state.score = static_cast<int32_t>(state.levelId * 100u);
        state.levelProgress = 0;
        state.cameraX = 320.0f;
        state.cameraY = 192.0f;
        state.cameraZoom = 1.0f;
        state.cameraRotation = 0.0f;
        state.actorCount = kActorCount;

        for (uint32_t i = 0u; i < kActorCount; ++i) {
            ActorState2D& a = state.actors[i];
            a = ActorState2D{};
            a.uuidHigh = UINT64_C(0xC0300000) + static_cast<uint64_t>(state.levelId);
            a.uuidLow = static_cast<uint64_t>(i + 1u);
            // Every 6th actor (after index 0) is parented to the previous root actor to exercise hierarchy transforms.
            if (i > 0u && (i % 6u) == 5u) {
                a.parentUuidHigh = a.uuidHigh;
                a.parentUuidLow = static_cast<uint64_t>(i);
                a.x = 18.0f;
                a.y = -12.0f;
            } else if ((i % 5u) == 4u) {
                // Intentionally offscreen actors to verify deterministic JobSystem culling.
                a.x = 1800.0f + static_cast<float>(i * 25u);
                a.y = 1400.0f + static_cast<float>(i * 17u);
            } else {
                a.x = 40.0f + static_cast<float>((i * 47u) % 560u);
                a.y = 32.0f + static_cast<float>((i * 31u) % 320u);
            }
            a.vx = static_cast<float>(static_cast<int32_t>((i + state.levelId) % 9u) - 4) * 14.0f;
            a.vy = static_cast<float>(static_cast<int32_t>((i * 3u + state.levelId) % 7u) - 3) * 11.0f;
            a.width = 16.0f + static_cast<float>(i % 20u);
            a.height = 14.0f + static_cast<float>((i * 5u) % 18u);
            a.rotation = static_cast<float>(i) * 0.125f;
            a.kind = i % 4u;
            a.hp = 100;
            a.colorRgba = 0xFF4080C0u + (i * 0x00030201u);
            a.active = true;
        }
        return Result<void>::Success();
    }

    Result<void> OnFixedTick(WorldSnapshotData& state, const SimulationInput& input,
                             const ScriptTickOutput*) noexcept override {
        const float dt = input.fixedDt;
        state.score += 5;
        state.levelProgress += 1;
        for (uint32_t i = 0u; i < state.actorCount && i < kMaxActors; ++i) {
            ActorState2D& a = state.actors[i];
            if (!a.active) {
                continue;
            }
            if (a.parentUuidLow == 0u) {
                a.x += (a.vx + input.move.x * 60.0f) * dt;
                a.y += (a.vy + input.move.y * 60.0f) * dt;
            }
            a.rotation += 0.05f * static_cast<float>((i % 3u) + 1u);
        }
        return Result<void>::Success();
    }
};

struct ParityRunResult {
    uint32_t activeWorkers = 0u;
    uint64_t worldHash = 0u;
    uint64_t fixedVisHash = 0u;
    uint64_t visualVisHash = 0u;
    uint64_t renderVisHash = 0u;
    uint64_t renderOrderHash = 0u;
    uint64_t transformHash = 0u;
    uint32_t visibleSprites = 0u;
    uint32_t culledSprites = 0u;
    uint64_t claimed = 0u;
    uint64_t returned = 0u;
    uint64_t stolen = 0u;
    uint32_t queuePeak = 0u;
    uint64_t waves = 0u;
    Array<ActorTransformCandidate> fixedTransforms;
    Array<ActorTransformCandidate> visualTransforms;
    Array<ActorVisibilityResult> fixedVis;
    Array<ActorVisibilityResult> visualVis;

    explicit ParityRunResult(AllocatorContext alloc) noexcept
        : fixedTransforms(alloc), visualTransforms(alloc), fixedVis(alloc), visualVis(alloc) {}
};

[[nodiscard]] ProjectConfig MakeBaseConfig(AllocatorContext alloc, rhi::IDevice* dev, IGameSimulation* sim) noexcept {
    ProjectConfig cfg{};
    cfg.allocator = alloc;
    cfg.device = dev;
    cfg.simulation = sim;
    cfg.gameId = StringView("rt2d_mt_parity");
    cfg.initialSceneName = StringView("stage_01");
    cfg.initialLocale = StringView("en-US");
    cfg.initialLevelId = 1u;
    cfg.enableUi = false;
    cfg.headless = true;
    cfg.runtimeMode = RuntimeMode::Runtime2D;
    cfg.driverPolicy = DriverSelectionPolicy::ExplicitRequired;
    cfg.simulationMode = SimulationMode::CustomSimulation;
    cfg.simulationModeExplicit = true;
    cfg.buildId = StringView("mt-parity-build");
    cfg.sessionId = UINT64_C(0xC0322001);
    cfg.requireExplicitSessionIdentity = true;
    return cfg;
}

[[nodiscard]] bool RunEndToEndParityConfig(int32_t policy, uint32_t visChunk, uint32_t trChunk,
                                           ParityRunResult& out) noexcept {
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        RTMT_CHECK(devRes.IsOk());
        rhi::NullDevice& dev = *devRes.Value();

        ParityArenaSimulation sim;
        ProjectConfig cfg = MakeBaseConfig(alloc, &dev, &sim);
        WorkerThreadConfig wcfg{};
        wcfg.policy = policy;
        wcfg.visibilityChunkSize = visChunk;
        wcfg.transformChunkSize = trChunk;

        Runtime2DApp app;
        RTMT_CHECK(app.InitializeWithWorkers(cfg, wcfg).IsOk());
        const ResolvedWorkerThreadConfig expected = InspectWorkerThreadPolicy(policy);
        RTMT_CHECK(expected.valid);
        RTMT_CHECK(app.WorkerThreadCount() == expected.resolvedWorkers);
        RTMT_CHECK(app.VisibilityJobGrain() == visChunk);
        RTMT_CHECK(app.TransformJobGrain() == trChunk);

        RTMT_CHECK(app.FeedKey(KeyD, true, false, 1000u).IsOk());
        RTMT_CHECK(app.StepFixedTicks(12u).IsOk());
        RTMT_CHECK(app.RenderFrame().IsOk());

        const RuntimeSnapshot snap = app.Snapshot();
        const RuntimeJobDiagnostics diag = app.QueryJobDiagnostics();
        const Span<const ActorTransformCandidate> fTr = app.LastActorTransformCandidates();
        const Span<const ActorTransformCandidate> vTr = app.LastVisualActorTransformCandidates();
        const Span<const ActorVisibilityResult> fVis = app.LastActorVisibility();
        const Span<const ActorVisibilityResult> vVis = app.LastVisualActorVisibility();

        RTMT_CHECK(snap.simTick == 12u);
        RTMT_CHECK(diag.configuredPolicy == policy);
        RTMT_CHECK(diag.activeWorkerCount == expected.resolvedWorkers);
        RTMT_CHECK(diag.visibilityChunkSize == visChunk);
        RTMT_CHECK(diag.transformChunkSize == trChunk);
        RTMT_CHECK(diag.claimed > 0u && diag.claimed == diag.returned);
        RTMT_CHECK(diag.waves > 0u);
        RTMT_CHECK(diag.transformPassesCommitted >= 12u);
        RTMT_CHECK(diag.visibilityPassesCommitted >= 12u);
        RTMT_CHECK(diag.lastTransformHash != 0u && diag.lastVisibilityHash != 0u);
        if (expected.resolvedWorkers > 0u) {
            RTMT_CHECK(diag.queuePeak > 0u);
        }
        RTMT_CHECK(fTr.Size() == ParityArenaSimulation::kActorCount);
        RTMT_CHECK(vTr.Size() == ParityArenaSimulation::kActorCount);
        RTMT_CHECK(fVis.Size() == ParityArenaSimulation::kActorCount);
        RTMT_CHECK(vVis.Size() == ParityArenaSimulation::kActorCount);
        RTMT_CHECK(snap.lastRenderStats.jobVisibleSprites > 0u);
        RTMT_CHECK(snap.lastRenderStats.jobCulledSprites > 0u);

        out.activeWorkers = diag.activeWorkerCount;
        out.worldHash = app.ComputeWorldStateHash();
        out.fixedVisHash = app.LastFixedStepVisibilityStats().visibilityHash;
        out.visualVisHash = app.LastVisualVisibilityStats().visibilityHash;
        out.renderVisHash = snap.lastRenderStats.visibilityHash;
        out.renderOrderHash = snap.lastRenderStats.orderHash;
        out.transformHash = diag.lastTransformHash;
        out.visibleSprites = snap.lastRenderStats.jobVisibleSprites;
        out.culledSprites = snap.lastRenderStats.jobCulledSprites;
        out.claimed = diag.claimed;
        out.returned = diag.returned;
        out.stolen = diag.stolen;
        out.queuePeak = diag.queuePeak;
        out.waves = diag.waves;

        out.fixedTransforms.Clear();
        out.visualTransforms.Clear();
        out.fixedVis.Clear();
        out.visualVis.Clear();
        RTMT_CHECK(out.fixedTransforms.Reserve(fTr.Size()) && out.visualTransforms.Reserve(vTr.Size()) &&
                   out.fixedVis.Reserve(fVis.Size()) && out.visualVis.Reserve(vVis.Size()));
        for (size_t i = 0u; i < fTr.Size(); ++i) {
            RTMT_CHECK(out.fixedTransforms.TryPushBack(fTr[i]) && out.visualTransforms.TryPushBack(vTr[i]) &&
                       out.fixedVis.TryPushBack(fVis[i]) && out.visualVis.TryPushBack(vVis[i]));
        }

        app.Shutdown();
        RTMT_CHECK(dev.WaitIdle().IsOk());
        RTMT_CHECK(dev.Stats().liveResources == 0u);
    }
    RTMT_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    return true;
}

[[nodiscard]] bool TestPolicyValidationAndReconfigurationSafety() noexcept {
    // Pure policy inspection & resolution.
    RTMT_CHECK(!InspectWorkerThreadPolicy(-2).valid);
    RTMT_CHECK(!InspectWorkerThreadPolicy(9).valid);
    RTMT_CHECK(ResolveWorkerThreadPolicy(-2).Code() == ErrorCode::InvalidArgument);
    RTMT_CHECK(ResolveWorkerThreadPolicy(9).Code() == ErrorCode::InvalidArgument);
    RTMT_CHECK(ResolveWorkerThreadPolicy(0).IsOk() && ResolveWorkerThreadPolicy(0).Value().resolvedWorkers == 0u);
    RTMT_CHECK(ResolveWorkerThreadPolicy(static_cast<int32_t>(WorkerThreadPolicy::Auto)).IsOk());

    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        RTMT_CHECK(devRes.IsOk());
        rhi::NullDevice& dev = *devRes.Value();

        ParityArenaSimulation sim;
        struct ReconfHookState {
            Runtime2DApp* app = nullptr;
            std::atomic<uint32_t> callbackReconfRejects{0u};
            bool attemptReconf = false;
        } hookState{};

        ProjectConfig cfg = MakeBaseConfig(alloc, &dev, &sim);
        cfg.visibilityJobHookContext = &hookState;
        cfg.visibilityJobHook = [](void* raw, uint64_t, uint32_t actorIdx) noexcept -> Result<void> {
            auto* st = static_cast<ReconfHookState*>(raw);
            if (st->attemptReconf && actorIdx == 0u && st->app != nullptr) {
                if (st->app->ReconfigureWorkerThreads(0).Code() == ErrorCode::InvalidState) {
                    st->callbackReconfRejects.fetch_add(1u, std::memory_order_relaxed);
                }
            }
            return Result<void>::Success();
        };

        Runtime2DApp app;
        hookState.app = &app;

        // Invalid startup policies reject cleanly without leaving half-initialized state.
        ProjectConfig badCfg = cfg;
        badCfg.workerThreadCount = 9u;
        RTMT_CHECK(app.Initialize(badCfg).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(!app.IsInitialized());

        WorkerThreadConfig badWcfg{};
        badWcfg.policy = -2;
        RTMT_CHECK(app.InitializeWithWorkers(cfg, badWcfg).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(!app.IsInitialized());
        badWcfg.policy = 2;
        badWcfg.transformChunkSize = 0u;
        RTMT_CHECK(app.InitializeWithWorkers(cfg, badWcfg).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(!app.IsInitialized());

        // Start cleanly with Auto (-1), then step & reconfigure live across policies.
        WorkerThreadConfig startWcfg{static_cast<int32_t>(WorkerThreadPolicy::Auto), 16u, 16u};
        RTMT_CHECK(app.InitializeWithWorkers(cfg, startWcfg).IsOk());
        RTMT_CHECK(app.StepFixedTicks(2u).IsOk());
        const uint64_t hashBeforeReconf = app.ComputeWorldStateHash();
        const uint32_t autoWorkers = app.WorkerThreadCount();

        // Reject invalid reconfiguration inside NoWaitScope while keeping existing session intact.
        {
            jobs::NoWaitScope scope;
            RTMT_CHECK(app.ReconfigureWorkerThreads(0).Code() == ErrorCode::InvalidState);
            RTMT_CHECK(app.ReconfigureWorkerThreads(2).Code() == ErrorCode::InvalidState);
            RTMT_CHECK(app.Initialize(cfg).Code() == ErrorCode::InvalidState);
        }
        RTMT_CHECK(app.IsInitialized());
        RTMT_CHECK(app.WorkerThreadCount() == autoWorkers);
        RTMT_CHECK(app.ComputeWorldStateHash() == hashBeforeReconf);

        // Reject invalid policies & zero chunk size on live session without disturbing it.
        RTMT_CHECK(app.ReconfigureWorkerThreads(-2).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(app.ReconfigureWorkerThreads(9).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(app.ReconfigureWorkerThreads(WorkerThreadConfig{2, 0u, 16u}).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(app.ReconfigureWorkerThreads(WorkerThreadConfig{2, 16u, 0u}).Code() == ErrorCode::InvalidArgument);
        RTMT_CHECK(app.WorkerThreadCount() == autoWorkers);

        // Valid live reconfigurations: Auto -> 0 -> 1 -> 2 -> 4 -> Auto.
        const int32_t validPolicies[] = {0, 1, 2, 4, static_cast<int32_t>(WorkerThreadPolicy::Auto)};
        for (size_t i = 0u; i < sizeof(validPolicies) / sizeof(validPolicies[0]); ++i) {
            RTMT_CHECK(app.ReconfigureWorkerThreads(WorkerThreadConfig{validPolicies[i], 8u, 12u}).IsOk());
            RTMT_CHECK(app.WorkerThreadCount() == InspectWorkerThreadPolicy(validPolicies[i]).resolvedWorkers);
            RTMT_CHECK(app.VisibilityJobGrain() == 8u && app.TransformJobGrain() == 12u);
        }

        // Reject ReconfigureWorkerThreads from INSIDE a running job callback while keeping session intact!
        hookState.attemptReconf = true;
        RTMT_CHECK(app.StepFixedTicks(1u).IsOk());
        hookState.attemptReconf = false;
        RTMT_CHECK(hookState.callbackReconfRejects.load(std::memory_order_acquire) == 1u);
        RTMT_CHECK(app.WorkerThreadCount() == InspectWorkerThreadPolicy(static_cast<int32_t>(WorkerThreadPolicy::Auto)).resolvedWorkers);
        RTMT_CHECK(app.CommittedStepCount() == 3u);

        app.Shutdown();
        RTMT_CHECK(dev.WaitIdle().IsOk());
        RTMT_CHECK(dev.Stats().liveResources == 0u);
    }
    RTMT_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("RTMT_POLICY_RECONF_PASS leaks=0\n");
    return true;
}

[[nodiscard]] bool TestMidFlightCancelAndWorldSwitchStaleTickets() noexcept {
    const int32_t policies[] = {0, 1, 2, 4};
    for (size_t pi = 0u; pi < sizeof(policies) / sizeof(policies[0]); ++pi) {
        const int32_t policy = policies[pi];
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            RTMT_CHECK(devRes.IsOk());
            rhi::NullDevice& dev = *devRes.Value();

            ParityArenaSimulation sim;
            struct FaultCtx {
                uint64_t failTick = 0u;
                uint32_t failActor = 17u;
            } fctx{};

            ProjectConfig cfg = MakeBaseConfig(alloc, &dev, &sim);
            cfg.visibilityJobHookContext = &fctx;
            cfg.visibilityJobHook = [](void* raw, uint64_t attemptTick, uint32_t actorIdx) noexcept -> Result<void> {
                auto* f = static_cast<FaultCtx*>(raw);
                if (f->failTick != 0u && attemptTick == f->failTick && actorIdx == f->failActor) {
                    return Result<void>::Failure(Error{ErrorCode::IOError, "RTMT", "mid-flight fault", actorIdx});
                }
                return Result<void>::Success();
            };

            Runtime2DApp app;
            RTMT_CHECK(app.InitializeWithWorkers(cfg, WorkerThreadConfig{policy, 7u, 7u}).IsOk());
            RTMT_CHECK(app.StepFixedTicks(4u).IsOk());
            RTMT_CHECK(app.RenderFrame().IsOk());

            // 1) Mid-flight fault during tick 5 -> clean rollback, zero partial commit!
            const uint64_t hashBeforeFault = app.ComputeWorldStateHash();
            const uint64_t visHashBeforeFault = app.LastFixedStepVisibilityStats().visibilityHash;
            const uint64_t trHashBeforeFault = app.QueryJobDiagnostics().lastTransformHash;
            fctx.failTick = 5u;
            RTMT_CHECK(app.StepFixedTicks(1u).IsErr());
            RTMT_CHECK(app.CommittedStepCount() == 4u);
            RTMT_CHECK(app.RolledBackStepCount() == 1u);
            RTMT_CHECK(app.ComputeWorldStateHash() == hashBeforeFault);
            RTMT_CHECK(app.LastFixedStepVisibilityStats().visibilityHash == visHashBeforeFault);
            RTMT_CHECK(app.QueryJobDiagnostics().lastTransformHash == trHashBeforeFault);

            // Clear fault and retry tick 5 -> succeeds cleanly!
            fctx.failTick = 0u;
            RTMT_CHECK(app.StepFixedTicks(1u).IsOk());
            RTMT_CHECK(app.CommittedStepCount() == 5u);

            // 2) World-switch stale ticket rejection with ZERO late writes!
            Result<RuntimeWorldTicket> oldTicketRes = app.BeginWorldJobTicket();
            RTMT_CHECK(oldTicketRes.IsOk() && oldTicketRes.Value().IsValid());
            const RuntimeWorldTicket oldTicket = oldTicketRes.Value();

            // Copy World 1 results to attempt a late write after switching to World 2.
            const Span<const ActorTransformCandidate> w1TrSpan = app.LastActorTransformCandidates();
            const Span<const ActorVisibilityResult> w1VisSpan = app.LastActorVisibility();
            Array<ActorTransformCandidate> w1Tr(alloc);
            Array<ActorVisibilityResult> w1Vis(alloc);
            RTMT_CHECK(w1Tr.Reserve(w1TrSpan.Size()) && w1Vis.Reserve(w1VisSpan.Size()));
            for (size_t i = 0u; i < w1TrSpan.Size(); ++i) {
                RTMT_CHECK(w1Tr.TryPushBack(w1TrSpan[i]) && w1Vis.TryPushBack(w1VisSpan[i]));
            }

            // Switch to level 2 (new WorldKey + incremented worldDataVersion).
            RTMT_CHECK(app.LoadLevel(2u, StringView("stage_02")).IsOk());
            RTMT_CHECK(app.ActiveWorldKey() != oldTicket.worldKey);
            RTMT_CHECK(app.StepFixedTicks(2u).IsOk());
            RTMT_CHECK(app.RenderFrame().IsOk());

            const uint64_t w2Hash = app.ComputeWorldStateHash();
            const uint64_t w2VisHash = app.LastFixedStepVisibilityStats().visibilityHash;
            const uint64_t w2TrHash = app.QueryJobDiagnostics().lastTransformHash;
            const uint64_t w2RendererVisHash = app.Renderer()->LastVisibilityHash();
            const uint64_t staleBefore = app.QueryJobDiagnostics().staleTicketsRejected;

            // Stale ticket from World 1 must be rejected with zero late writes.
            RTMT_CHECK(app.CompleteWorldJobTicket(oldTicket).Code() == ErrorCode::StaleLease);
            RTMT_CHECK(app.CommitWorldJobResults(oldTicket, w1Tr.AsSpan(), w1Vis.AsSpan()).Code() ==
                       ErrorCode::StaleLease);

            // Tampered session and tampered version tickets must also be rejected with zero late writes.
            Result<RuntimeWorldTicket> validTicketRes = app.BeginWorldJobTicket();
            RTMT_CHECK(validTicketRes.IsOk());
            RuntimeWorldTicket badSession = validTicketRes.Value();
            badSession.session += 999u;
            RTMT_CHECK(app.CommitWorldJobResults(badSession, w1Tr.AsSpan(), w1Vis.AsSpan()).Code() ==
                       ErrorCode::CrossContext);
            RuntimeWorldTicket badVersion = validTicketRes.Value();
            badVersion.version += 1u;
            RTMT_CHECK(app.CommitWorldJobResults(badVersion, w1Tr.AsSpan(), w1Vis.AsSpan()).Code() ==
                       ErrorCode::StaleLease);

            // Restart invalidates even a previously acquired World 2 ticket.
            RTMT_CHECK(app.Restart().IsOk());
            const uint64_t postRestartHash = app.ComputeWorldStateHash();
            const uint64_t postRestartTrHash = app.QueryJobDiagnostics().lastTransformHash;
            const uint64_t postRestartVisHash = app.LastFixedStepVisibilityStats().visibilityHash;
            RTMT_CHECK(app.CommitWorldJobResults(validTicketRes.Value(), w1Tr.AsSpan(), w1Vis.AsSpan()).Code() ==
                       ErrorCode::StaleLease);

            RTMT_CHECK(app.ComputeWorldStateHash() == postRestartHash);
            RTMT_CHECK(app.QueryJobDiagnostics().lastTransformHash == postRestartTrHash);
            RTMT_CHECK(app.LastFixedStepVisibilityStats().visibilityHash == postRestartVisHash);
            RTMT_CHECK(app.QueryJobDiagnostics().staleTicketsRejected >= staleBefore + 5u);
            RTMT_CHECK(w2Hash != 0u && w2VisHash != 0u && w2TrHash != 0u && w2RendererVisHash != 0u);

            // Valid fresh ticket commit on the current world succeeds and cannot be replayed twice.
            Result<RuntimeWorldTicket> freshRes = app.BeginWorldJobTicket();
            RTMT_CHECK(freshRes.IsOk());
            const Span<const ActorTransformCandidate> curTrSpan = app.LastActorTransformCandidates();
            const Span<const ActorVisibilityResult> curVisSpan = app.LastActorVisibility();
            Array<ActorTransformCandidate> curTr(alloc);
            Array<ActorVisibilityResult> curVis(alloc);
            RTMT_CHECK(curTr.Reserve(curTrSpan.Size()) && curVis.Reserve(curVisSpan.Size()));
            for (size_t i = 0u; i < curTrSpan.Size(); ++i) {
                RTMT_CHECK(curTr.TryPushBack(curTrSpan[i]) && curVis.TryPushBack(curVisSpan[i]));
            }
            RTMT_CHECK(app.CommitWorldJobResults(freshRes.Value(), curTr.AsSpan(), curVis.AsSpan()).IsOk());
            RTMT_CHECK(app.CommitWorldJobResults(freshRes.Value(), curTr.AsSpan(), curVis.AsSpan()).IsErr());

            app.Shutdown();
            RTMT_CHECK(dev.WaitIdle().IsOk());
            RTMT_CHECK(dev.Stats().liveResources == 0u);
        }
        RTMT_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
    printf("RTMT_CANCEL_AND_STALE_TICKET_PASS workers=0,1,2,4 leaks=0\n");
    return true;
}

[[nodiscard]] bool TestShutdownSameSessionRebuildIsolation() noexcept {
    // CORE-15: Destroy world via Shutdown() and rebuild a new Runtime2DApp with the EXACT SAME sessionId.
    // Late tickets/results captured from the destroyed world MUST be rejected with zero mutation to the new world.
    const int32_t policies[] = {0, 1, 2, 4, 8, static_cast<int32_t>(WorkerThreadPolicy::Auto)};
    for (size_t pi = 0u; pi < sizeof(policies) / sizeof(policies[0]); ++pi) {
        const int32_t policy = policies[pi];
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            RTMT_CHECK(devRes.IsOk());
            rhi::NullDevice& dev = *devRes.Value();

            ParityArenaSimulation sim;
            ProjectConfig cfg = MakeBaseConfig(alloc, &dev, &sim);
            cfg.sessionId = UINT64_C(0xC0155E550001) + static_cast<uint64_t>(pi);
            WorkerThreadConfig wcfg{policy, 7u, 7u};

            RuntimeWorldTicket staleTicket{};
            Array<ActorTransformCandidate> staleTr(alloc);
            Array<ActorVisibilityResult> staleVis(alloc);
            {
                Runtime2DApp appOld;
                RTMT_CHECK(appOld.InitializeWithWorkers(cfg, wcfg).IsOk());
                RTMT_CHECK(appOld.StepFixedTicks(3u).IsOk());
                RTMT_CHECK(appOld.RenderFrame().IsOk());

                Result<RuntimeWorldTicket> tRes = appOld.BeginWorldJobTicket();
                RTMT_CHECK(tRes.IsOk() && tRes.Value().IsValid());
                staleTicket = tRes.Value();

                const Span<const ActorTransformCandidate> trSpan = appOld.LastActorTransformCandidates();
                const Span<const ActorVisibilityResult> visSpan = appOld.LastActorVisibility();
                RTMT_CHECK(staleTr.Reserve(trSpan.Size()) && staleVis.Reserve(visSpan.Size()));
                for (size_t i = 0u; i < trSpan.Size(); ++i) {
                    RTMT_CHECK(staleTr.TryPushBack(trSpan[i]) && staleVis.TryPushBack(visSpan[i]));
                }
                appOld.Shutdown();
            }

            {
                Runtime2DApp appNew;
                RTMT_CHECK(appNew.InitializeWithWorkers(cfg, wcfg).IsOk());
                RTMT_CHECK(appNew.StepFixedTicks(1u).IsOk());
                RTMT_CHECK(appNew.RenderFrame().IsOk());

                const uint64_t newWorldHash = appNew.ComputeWorldStateHash();
                const uint64_t newVisHash = appNew.LastFixedStepVisibilityStats().visibilityHash;
                const uint64_t newTrHash = appNew.QueryJobDiagnostics().lastTransformHash;

                // Late callback from destroyed world (same sessionId, reused slot!) must fail with zero writes.
                RTMT_CHECK(appNew.CompleteWorldJobTicket(staleTicket).IsErr());
                RTMT_CHECK(appNew.CommitWorldJobResults(staleTicket, staleTr.AsSpan(), staleVis.AsSpan()).IsErr());

                RTMT_CHECK(appNew.ComputeWorldStateHash() == newWorldHash);
                RTMT_CHECK(appNew.LastFixedStepVisibilityStats().visibilityHash == newVisHash);
                RTMT_CHECK(appNew.QueryJobDiagnostics().lastTransformHash == newTrHash);

                // Subsequent valid fixed step and render succeed cleanly.
                RTMT_CHECK(appNew.StepFixedTicks(2u).IsOk());
                RTMT_CHECK(appNew.RenderFrame().IsOk());
                RTMT_CHECK(appNew.CommittedStepCount() == 3u);
                appNew.Shutdown();
            }

            staleTr.Reset();
            staleVis.Reset();
            RTMT_CHECK(dev.WaitIdle().IsOk());
            RTMT_CHECK(dev.Stats().liveResources == 0u);
        }
        RTMT_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
    printf("RTMT_SAME_SESSION_REBUILD_ISOLATION_PASS policies=0,1,2,4,8,auto leaks=0\n");
    return true;
}

[[nodiscard]] bool TestRuntime2DMultiFaultFirstErrorParity() noexcept {
    // CORE-16 (F1 formal consumer check): Multi-actor fault in Runtime2DApp visibility pass where
    // an earlier chunk (actor 10) fails slowly with InvalidState@1010 while a tail chunk (actor 55)
    // fails immediately with IOError@5555 -> EVERY worker policy (0/1/2/4/8/Auto) MUST report the
    // exact same first error (InvalidState@1010), roll back cleanly, and recover on retry.
    const int32_t policies[] = {0, 1, 2, 4, 8, static_cast<int32_t>(WorkerThreadPolicy::Auto)};
    uint64_t refRecoveryHash = 0u;

    for (size_t pi = 0u; pi < sizeof(policies) / sizeof(policies[0]); ++pi) {
        const int32_t policy = policies[pi];
        HeapAllocator heap;
        AllocatorContext alloc = heap.Context();
        {
            auto devRes = MakeNullDevice(alloc);
            RTMT_CHECK(devRes.IsOk());
            rhi::NullDevice& dev = *devRes.Value();

            ParityArenaSimulation sim;
            struct MultiFaultCtx {
                uint64_t failTick = 0u;
            } mfctx{};

            ProjectConfig cfg = MakeBaseConfig(alloc, &dev, &sim);
            cfg.visibilityJobHookContext = &mfctx;
            cfg.visibilityJobHook = [](void* raw, uint64_t attemptTick, uint32_t actorIdx) noexcept -> Result<void> {
                const auto* f = static_cast<const MultiFaultCtx*>(raw);
                if (f->failTick != 0u && attemptTick == f->failTick) {
                    if (actorIdx == 55u) {
                        return Result<void>::Failure(Error{ErrorCode::IOError, "RTMT_F1", "tail fast fail", 5555u});
                    }
                    if (actorIdx == 10u) {
                        volatile uint32_t sink = actorIdx;
                        for (unsigned s = 0u; s < 12000u; ++s) {
                            sink = sink * UINT32_C(1664525) + UINT32_C(1013904223);
                        }
                        (void)sink;
                        return Result<void>::Failure(
                            Error{ErrorCode::InvalidState, "RTMT_F1", "earlier slow fail", 1010u});
                    }
                }
                return Result<void>::Success();
            };

            Runtime2DApp app;
            RTMT_CHECK(app.InitializeWithWorkers(cfg, WorkerThreadConfig{policy, 7u, 7u}).IsOk());
            RTMT_CHECK(app.StepFixedTicks(3u).IsOk());
            RTMT_CHECK(app.RenderFrame().IsOk());

            const uint64_t hashBefore = app.ComputeWorldStateHash();
            const uint64_t visBefore = app.LastFixedStepVisibilityStats().visibilityHash;
            const uint64_t trBefore = app.QueryJobDiagnostics().lastTransformHash;

            mfctx.failTick = 4u;
            Result<void> failStep = app.StepFixedTicks(1u);
            RTMT_CHECK(failStep.IsErr());
            RTMT_CHECK(failStep.Code() == ErrorCode::InvalidState);
            RTMT_CHECK(failStep.GetError().position == 1010u);
            RTMT_CHECK(app.CommittedStepCount() == 3u);
            RTMT_CHECK(app.RolledBackStepCount() == 1u);
            RTMT_CHECK(app.ComputeWorldStateHash() == hashBefore);
            RTMT_CHECK(app.LastFixedStepVisibilityStats().visibilityHash == visBefore);
            RTMT_CHECK(app.QueryJobDiagnostics().lastTransformHash == trBefore);

            mfctx.failTick = 0u;
            RTMT_CHECK(app.StepFixedTicks(2u).IsOk());
            RTMT_CHECK(app.RenderFrame().IsOk());
            RTMT_CHECK(app.CommittedStepCount() == 5u);

            const uint64_t recHash = app.ComputeWorldStateHash();
            if (pi == 0u) {
                refRecoveryHash = recHash;
                RTMT_CHECK(refRecoveryHash != 0u);
            } else {
                RTMT_CHECK(recHash == refRecoveryHash);
            }

            app.Shutdown();
            RTMT_CHECK(dev.WaitIdle().IsOk());
            RTMT_CHECK(dev.Stats().liveResources == 0u);
        }
        RTMT_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    }
    printf("RTMT_MULTIFAULT_FIRST_ERR_PARITY_PASS err=InvalidState@1010 recovery_hash=%016llx policies=0,1,2,4,8,auto "
           "leaks=0\n",
           static_cast<unsigned long long>(refRecoveryHash));
    return true;
}

[[nodiscard]] bool TestLiveReconfigureBitParity(const ParityRunResult& baseline) noexcept {
    // CORE-16: Rotate worker policy live across ticks (0 -> 1 -> 2 -> 4 -> 8 -> Auto -> 0) and verify
    // bit-identical world, transform, visibility, and render outputs against the single-thread baseline.
    HeapAllocator heap;
    AllocatorContext alloc = heap.Context();
    {
        auto devRes = MakeNullDevice(alloc);
        RTMT_CHECK(devRes.IsOk());
        rhi::NullDevice& dev = *devRes.Value();

        ParityArenaSimulation sim;
        ProjectConfig cfg = MakeBaseConfig(alloc, &dev, &sim);
        Runtime2DApp app;
        RTMT_CHECK(app.InitializeWithWorkers(cfg, WorkerThreadConfig{0, 16u, 16u}).IsOk());
        RTMT_CHECK(app.FeedKey(KeyD, true, false, 1000u).IsOk());

        const int32_t schedule[12] = {
            0, 1, 2, 4, 8, static_cast<int32_t>(WorkerThreadPolicy::Auto),
            4, 2, 1, 0, 8, static_cast<int32_t>(WorkerThreadPolicy::Auto),
        };
        const uint32_t chunkSchedule[4] = {1u, 7u, 16u, 64u};
        for (unsigned step = 0u; step < 12u; ++step) {
            const uint32_t chunk = chunkSchedule[step % 4u];
            RTMT_CHECK(app.ReconfigureWorkerThreads(WorkerThreadConfig{schedule[step], chunk, chunk}).IsOk());
            RTMT_CHECK(app.StepFixedTicks(1u).IsOk());
        }
        RTMT_CHECK(app.RenderFrame().IsOk());

        const RuntimeSnapshot snap = app.Snapshot();
        const RuntimeJobDiagnostics diag = app.QueryJobDiagnostics();
        RTMT_CHECK(app.ComputeWorldStateHash() == baseline.worldHash);
        RTMT_CHECK(app.LastFixedStepVisibilityStats().visibilityHash == baseline.fixedVisHash);
        RTMT_CHECK(app.LastVisualVisibilityStats().visibilityHash == baseline.visualVisHash);
        RTMT_CHECK(snap.lastRenderStats.visibilityHash == baseline.renderVisHash);
        RTMT_CHECK(snap.lastRenderStats.orderHash == baseline.renderOrderHash);
        RTMT_CHECK(diag.lastTransformHash == baseline.transformHash);
        RTMT_CHECK(snap.lastRenderStats.jobVisibleSprites == baseline.visibleSprites);
        RTMT_CHECK(snap.lastRenderStats.jobCulledSprites == baseline.culledSprites);

        const Span<const ActorTransformCandidate> fTr = app.LastActorTransformCandidates();
        const Span<const ActorTransformCandidate> vTr = app.LastVisualActorTransformCandidates();
        const Span<const ActorVisibilityResult> fVis = app.LastActorVisibility();
        const Span<const ActorVisibilityResult> vVis = app.LastVisualActorVisibility();
        RTMT_CHECK(fTr.Size() == baseline.fixedTransforms.Size());
        for (size_t i = 0u; i < baseline.fixedTransforms.Size(); ++i) {
            RTMT_CHECK(TransformCandidateEqual(fTr[i], baseline.fixedTransforms[i]));
            RTMT_CHECK(TransformCandidateEqual(vTr[i], baseline.visualTransforms[i]));
            RTMT_CHECK(VisibilityResultEqual(fVis[i], baseline.fixedVis[i]));
            RTMT_CHECK(VisibilityResultEqual(vVis[i], baseline.visualVis[i]));
        }

        app.Shutdown();
        RTMT_CHECK(dev.WaitIdle().IsOk());
        RTMT_CHECK(dev.Stats().liveResources == 0u);
    }
    RTMT_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u && heap.InvalidDeallocationCount() == 0u);
    printf("RTMT_LIVE_RECONF_PARITY_PASS world=%016llx tr=%016llx vis=%016llx leaks=0\n",
           static_cast<unsigned long long>(baseline.worldHash), static_cast<unsigned long long>(baseline.transformHash),
           static_cast<unsigned long long>(baseline.fixedVisHash));
    return true;
}

} // namespace

int main() {
    if (!TestPolicyValidationAndReconfigurationSafety()) {
        return 1;
    }

    HeapAllocator refHeap;
    ParityRunResult baseline(refHeap.Context());
    if (!RunEndToEndParityConfig(0, 64u, 64u, baseline)) {
        return 1;
    }

    struct Case {
        int32_t policy;
        uint32_t visChunk;
        uint32_t trChunk;
    };
    const Case cases[] = {
        {0, 1u, 1u},
        {0, 7u, 16u},
        {1, 64u, 64u},
        {1, 7u, 16u},
        {2, 64u, 64u},
        {2, 7u, 16u},
        {2, 1u, 1u},
        {4, 64u, 64u},
        {4, 7u, 16u},
        {4, 1u, 1u},
        {8, 16u, 7u},
        {static_cast<int32_t>(WorkerThreadPolicy::Auto), 16u, 16u},
    };

    for (size_t ci = 0u; ci < sizeof(cases) / sizeof(cases[0]); ++ci) {
        const Case& c = cases[ci];
        HeapAllocator caseHeap;
        ParityRunResult cur(caseHeap.Context());
        if (!RunEndToEndParityConfig(c.policy, c.visChunk, c.trChunk, cur)) {
            fprintf(stderr, "RTMT_FAIL parity policy=%d visChunk=%u trChunk=%u\n", c.policy, c.visChunk, c.trChunk);
            return 1;
        }
        RTMT_CHECK(cur.worldHash == baseline.worldHash);
        RTMT_CHECK(cur.fixedVisHash == baseline.fixedVisHash);
        RTMT_CHECK(cur.visualVisHash == baseline.visualVisHash);
        RTMT_CHECK(cur.renderVisHash == baseline.renderVisHash);
        RTMT_CHECK(cur.renderOrderHash == baseline.renderOrderHash);
        RTMT_CHECK(cur.transformHash == baseline.transformHash);
        RTMT_CHECK(cur.visibleSprites == baseline.visibleSprites);
        RTMT_CHECK(cur.culledSprites == baseline.culledSprites);
        RTMT_CHECK(cur.fixedTransforms.Size() == baseline.fixedTransforms.Size());
        RTMT_CHECK(cur.visualTransforms.Size() == baseline.visualTransforms.Size());
        RTMT_CHECK(cur.fixedVis.Size() == baseline.fixedVis.Size());
        RTMT_CHECK(cur.visualVis.Size() == baseline.visualVis.Size());
        for (size_t i = 0u; i < baseline.fixedTransforms.Size(); ++i) {
            RTMT_CHECK(TransformCandidateEqual(cur.fixedTransforms[i], baseline.fixedTransforms[i]));
            RTMT_CHECK(TransformCandidateEqual(cur.visualTransforms[i], baseline.visualTransforms[i]));
            RTMT_CHECK(VisibilityResultEqual(cur.fixedVis[i], baseline.fixedVis[i]));
            RTMT_CHECK(VisibilityResultEqual(cur.visualVis[i], baseline.visualVis[i]));
        }
        printf("RTMT_PARITY_CELL policy=%d active=%u visChunk=%u trChunk=%u claimed=%llu stolen=%llu peak=%u waves=%llu "
               "world=%016llx tr=%016llx vis=%016llx pass=1\n",
               c.policy, cur.activeWorkers, c.visChunk, c.trChunk, static_cast<unsigned long long>(cur.claimed),
               static_cast<unsigned long long>(cur.stolen), cur.queuePeak, static_cast<unsigned long long>(cur.waves),
               static_cast<unsigned long long>(cur.worldHash), static_cast<unsigned long long>(cur.transformHash),
               static_cast<unsigned long long>(cur.fixedVisHash));
    }

    if (!TestMidFlightCancelAndWorldSwitchStaleTickets()) {
        return 1;
    }
    if (!TestShutdownSameSessionRebuildIsolation()) {
        return 1;
    }
    if (!TestRuntime2DMultiFaultFirstErrorParity()) {
        return 1;
    }
    if (!TestLiveReconfigureBitParity(baseline)) {
        return 1;
    }

    printf("RTMT_ALL_PASS leaks=0\n");
    return 0;
}
