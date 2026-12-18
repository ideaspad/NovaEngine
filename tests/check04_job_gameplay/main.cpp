#include "gameplay_sim.hpp"

#include <stdio.h>
#include <stdlib.h>

namespace {

using namespace nova;
using namespace nova::check04;

#define CHECK04_ASSERT(expr)                                                                                           \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "CHECK04_FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                                    \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

[[nodiscard]] bool PopulateSceneWorld(SceneWorld& world, Span<const ActorState> actors,
                                      Span<EntityHandle> outHandles) noexcept {
    CHECK04_ASSERT(actors.Size() == outHandles.Size());
    for (uint32_t i = 0; i < actors.Size(); ++i) {
        const ActorState& a = actors[i];
        const Attributes attr{0, {}};
        const Transform2D xform = Transform2D::Translation(Vec2(static_cast<float>(a.x), static_cast<float>(a.y)));
        Result<EntityHandle> spawned = world.Spawn(MakeActorUuid(i), attr, xform);
        CHECK04_ASSERT(spawned.IsOk());
        outHandles[i] = spawned.Value();
    }
    // Establish real hierarchy: squad leaders 1..8 under hero 0; drones 9..24 under their squad leaders.
    for (uint32_t leader = 1u; leader <= 8u && leader < actors.Size(); ++leader) {
        Result<void> linked = world.SetParent(outHandles[leader], outHandles[0]);
        CHECK04_ASSERT(linked.IsOk());
    }
    for (uint32_t drone = 9u; drone <= 24u && drone < actors.Size(); ++drone) {
        const uint32_t leader = 1u + (drone % 8u);
        Result<void> linked = world.SetParent(outHandles[drone], outHandles[leader]);
        CHECK04_ASSERT(linked.IsOk());
    }
    Result<unsigned> refreshed = world.Refresh();
    CHECK04_ASSERT(refreshed.IsOk());
    return true;
}

[[nodiscard]] bool RunGameplayTrajectory(bool useScheduler, unsigned requestedWorkers,
                                         Array<scene::Bytes>* refCanonicalOut, AllocatorContext refCanonicalAlloc,
                                         const Array<scene::Bytes>* refCanonicalCompare,
                                         RunReport& report) noexcept {
    report = {};
    report.useScheduler = useScheduler;
    report.requestedWorkers = requestedWorkers;

    HeapAllocator heap;
    {
        const AllocatorContext alloc = heap.Context();

        jobs::Chain diag{};
        Result<jobs::Plan> dagPlanRes = CompileGameplayDag(diag);
        CHECK04_ASSERT(dagPlanRes.IsOk());
        const jobs::Plan dagPlan = dagPlanRes.Value();
        CHECK04_ASSERT(dagPlan.Valid());
        // Verify write-write conflict serialization: ScoreAccumB (node 6) requires ScoreAccumA (node 5).
        CHECK04_ASSERT((dagPlan.requiresMask[6] & (uint32_t{1} << 5u)) != 0u);

        jobs::JobSystem jobs;
        if (useScheduler) {
            Result<void> started = jobs.Start(alloc, requestedWorkers);
            CHECK04_ASSERT(started.IsOk());
            CHECK04_ASSERT(jobs.Workers() == ExpectedWorkerCount(requestedWorkers));
            report.actualWorkers = jobs.Workers();
        } else {
            report.actualWorkers = 0u;
        }

        WorldManager wm(alloc, kSessionId, 1u);
        Result<WorldKey> wkRes = wm.Create(kWorldCapacity);
        CHECK04_ASSERT(wkRes.IsOk());
        const WorldKey worldKey = wkRes.Value();
        SceneWorld* world = wm.Find(worldKey);
        CHECK04_ASSERT(world != nullptr);

        Array<ActorState> liveActors(alloc);
        Array<ActorState> frozenActors(alloc);
        Array<ActorState> candidateActors(alloc);
        Array<EntityHandle> handles(alloc);
        Array<uint32_t> actorIndices(alloc);
        Array<uint32_t> batchValues(alloc);
        Array<jobs::Fact> sortedFacts(alloc);
        Array<jobs::Output> directOutputs(alloc);
        CHECK04_ASSERT(scene::PrepareColumn(liveActors, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(frozenActors, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(candidateActors, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(handles, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(actorIndices, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(batchValues, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(sortedFacts, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(directOutputs, kActorCount));

        InitializeActors(liveActors.AsSpan());
        for (uint32_t i = 0; i < kActorCount; ++i) {
            actorIndices.Data()[i] = i;
        }
        CHECK04_ASSERT(PopulateSceneWorld(*world, liveActors.AsSpan(), handles.AsSpan()));

        Result<InputLog> logRes = BuildDeterministicTrajectory();
        CHECK04_ASSERT(logRes.IsOk());
        const InputLog inputLog = logRes.Value();
        Timeline timeline(alloc);
        Result<void> cfgRes = timeline.Configure(MakeReplayHeader(), inputLog, false);
        CHECK04_ASSERT(cfgRes.IsOk());

        // Per-tick state shared between FixedUpdate stage hook and outer frame loop (owner thread only).
        struct SimDriver {
            SceneWorld* world = nullptr;
            Timeline* timeline = nullptr;
            WorldKey worldKey = 0;
            jobs::JobSystem* jobs = nullptr;
            const jobs::Plan* dagPlan = nullptr;
            AllocatorContext alloc{};
            bool useScheduler = true;
            Array<ActorState>* live = nullptr;
            Array<ActorState>* frozen = nullptr;
            Array<ActorState>* candidate = nullptr;
            Array<EntityHandle>* handles = nullptr;
            Array<uint32_t>* indices = nullptr;
            Array<uint32_t>* values = nullptr;
            Array<jobs::Fact>* facts = nullptr;
            Array<jobs::Output>* directOut = nullptr;
            RunReport* report = nullptr;
            uint64_t nextRequest = 1u;
            int32_t runningHeroScore = 0;
            int32_t lastTickScoreDelta = 0;
            uint32_t lastThreatDigest = 0;
            bool stageFailed = false;
        };

        SimDriver driver{};
        driver.world = world;
        driver.timeline = &timeline;
        driver.worldKey = worldKey;
        driver.jobs = &jobs;
        driver.dagPlan = &dagPlan;
        driver.alloc = alloc;
        driver.useScheduler = useScheduler;
        driver.live = &liveActors;
        driver.frozen = &frozenActors;
        driver.candidate = &candidateActors;
        driver.handles = &handles;
        driver.indices = &actorIndices;
        driver.values = &batchValues;
        driver.facts = &sortedFacts;
        driver.directOut = &directOutputs;
        driver.report = &report;

        auto onControlPump = [](void* raw) {
            SimDriver& d = *static_cast<SimDriver*>(raw);
            ++d.report->totalControlPumps;
        };
        timeline.control = Callback<void()>(onControlPump, &driver);

        auto onStageHook = [](void* raw, SceneStage stage) {
            SimDriver& driver = *static_cast<SimDriver*>(raw);
            if (stage != SceneStage::FixedUpdate || driver.stageFailed) {
                return;
            }
            const TickState& ts = driver.timeline->State();
            const uint64_t tick = ts.tick;

            // Freeze immutable actor snapshot before dispatch.
            memcpy(driver.frozen->Data(), driver.live->Data(), sizeof(ActorState) * kActorCount);

            GameplayBatchContext batchCtx{};
            batchCtx.frozen = driver.frozen->Data();
            batchCtx.candidate = driver.candidate->Data();
            batchCtx.actorCount = kActorCount;
            batchCtx.tick = tick;
            batchCtx.inputImpulse = ClampI32(ts.total % 23, -15, 15);
            batchCtx.tickRandom = ts.random;

            // Phase 1: 513-entity parallel update/collision/scoring batch (17 chunks, grain=32).
            if (driver.useScheduler) {
                jobs::Batch batch(driver.alloc);
                const jobs::Identity ticket{kSessionId, driver.worldKey, driver.nextRequest++, tick};
                Result<void> sub = batch.ParallelFor(*driver.jobs, ticket, driver.indices->AsSpan(), kChunkCount,
                                                     &GameplayChunkTransform, &batchCtx, kChunkGrain);
                if (!sub) {
                    driver.stageFailed = true;
                    return;
                }
                Result<void> fin = batch.Finish(ticket, driver.values->AsSpan(), driver.facts->AsSpan());
                if (!fin) {
                    driver.stageFailed = true;
                    return;
                }
                const jobs::Metrics m = driver.jobs->Last();
                ++driver.report->schedulerDispatches;
                driver.report->totalClaimed += m.claimed;
                driver.report->totalReturned += m.returned;
                driver.report->totalStolen += m.stolen;
                driver.report->totalSleeps = m.sleeps;
                if (m.peakReady > driver.report->peakReady) {
                    driver.report->peakReady = m.peakReady;
                }
                if (m.claimed != kChunkCount || m.returned != kChunkCount) {
                    driver.stageFailed = true;
                    return;
                }
            } else {
                // Non-scheduler baseline: execute identical pure chunk transform directly in sequence.
                for (unsigned c = 0; c < kChunkCount; ++c) {
                    const unsigned start = c * kChunkGrain;
                    const unsigned left = kActorCount - start;
                    const unsigned count = left < kChunkGrain ? left : kChunkGrain;
                    const jobs::Chunk range{start, count};
                    Result<void> r = GameplayChunkTransform(
                        &batchCtx, c, range, driver.indices->AsSpan().Subspan(start, count),
                        driver.directOut->AsSpan().Subspan(start, count));
                    if (!r) {
                        driver.stageFailed = true;
                        return;
                    }
                }
                for (uint32_t i = 0; i < kActorCount; ++i) {
                    driver.values->Data()[i] = driver.directOut->Data()[i].value;
                    driver.facts->Data()[i] = driver.directOut->Data()[i].fact;
                }
                SortFactsInPlace(driver.facts->AsSpan());
            }

            // Phase 2: 8-node gameplay system DAG (4-way parallel fan-out + conflict-serialized score merge).
            GameplayDagContext dagCtx{};
            dagCtx.actors = driver.candidate->Data();
            dagCtx.actorCount = kActorCount;
            dagCtx.tick = tick;

            if (driver.useScheduler) {
                const jobs::Identity dagTicket{kSessionId, driver.worldKey, driver.nextRequest++, tick};
                Result<void> sub = driver.jobs->Submit(*driver.dagPlan, dagTicket, &GameplayDagWork, &dagCtx,
                                                       &GameplayDagRelease);
                if (!sub) {
                    driver.stageFailed = true;
                    return;
                }
                Result<void> waitRes = driver.jobs->Wait(dagTicket);
                if (!waitRes) {
                    driver.stageFailed = true;
                    return;
                }
                const jobs::Metrics m = driver.jobs->Last();
                ++driver.report->schedulerDispatches;
                driver.report->totalClaimed += m.claimed;
                driver.report->totalReturned += m.returned;
                driver.report->totalStolen += m.stolen;
                driver.report->totalSleeps = m.sleeps;
                if (m.peakReady > driver.report->peakReady) {
                    driver.report->peakReady = m.peakReady;
                }
                if (m.claimed != kDagNodeCount || m.returned != kDagNodeCount) {
                    driver.stageFailed = true;
                    return;
                }
                for (unsigned n = 0; n < kDagNodeCount; ++n) {
                    if (dagCtx.releaseCounts[n].load(std::memory_order_relaxed) != 1u) {
                        driver.stageFailed = true;
                        return;
                    }
                }
            } else {
                for (unsigned i = 0; i < driver.dagPlan->count; ++i) {
                    const unsigned node = driver.dagPlan->order[i];
                    Result<void> r = GameplayDagWork(&dagCtx, node);
                    if (!r) {
                        driver.stageFailed = true;
                        return;
                    }
                }
            }

            // Phase 3: Owner-thread deterministic merge into authoritative SceneWorld + Timeline.
            memcpy(driver.live->Data(), driver.candidate->Data(), sizeof(ActorState) * kActorCount);
            for (uint32_t i = 0; i < kActorCount; ++i) {
                const ActorState& a = driver.live->Data()[i];
                const EntityHandle h = driver.handles->Data()[i];
                if (!a.alive || !h.IsValid()) {
                    continue;
                }
                const Transform2D loc =
                    Transform2D::Translation(Vec2(static_cast<float>(a.x), static_cast<float>(a.y)));
                if (!driver.world->SetLocal(h, loc)) {
                    driver.stageFailed = true;
                    return;
                }
            }

            // Emit 8 deterministic aggregated gameplay facts into SceneWorld's EventQueue.
            for (uint32_t bucket = 0; bucket < 8u; ++bucket) {
                const uint32_t sampleIdx = bucket * 64u;
                const jobs::Fact& sampleFact = driver.facts->Data()[sampleIdx];
                const int32_t amt = static_cast<int32_t>(driver.values->Data()[sampleIdx] & 0xFFu) +
                                    static_cast<int32_t>(dagCtx.quadrantCounts[bucket & 3u]);
                const SceneEvent ev{{tick, 2u, 10u + bucket, sampleFact.sourceKey, bucket}, amt};
                if (!driver.timeline->Emit(ev)) {
                    driver.stageFailed = true;
                    return;
                }
            }

            // Periodic deferred hierarchy reparenting (commits cleanly at SceneWorld::CommitInternal).
            if (tick == 10u || tick == 20u || tick == 40u || tick == 50u) {
                const uint32_t droneIdx = 9u + static_cast<uint32_t>(tick / 10u);
                const uint32_t newLeaderIdx = 1u + static_cast<uint32_t>((tick / 10u + 3u) % 8u);
                if (!driver.world->DeferParent({driver.worldKey, driver.handles->Data()[droneIdx]},
                                               {driver.worldKey, driver.handles->Data()[newLeaderIdx]})) {
                    driver.stageFailed = true;
                    return;
                }
                ++driver.report->structuralReparents;
            }

            // Periodic deferred destruction of defeated expendable actors.
            if (tick == 15u || tick == 45u) {
                const uint32_t victimIdx = (tick == 15u) ? 500u : 501u;
                if (!driver.world->Destroy({driver.worldKey, driver.handles->Data()[victimIdx]})) {
                    driver.stageFailed = true;
                    return;
                }
                driver.live->Data()[victimIdx].alive = 0u;
                driver.handles->Data()[victimIdx] = {};
                ++driver.report->structuralDestroys;
            }

            driver.lastTickScoreDelta = dagCtx.finalTickScoreDelta;
            driver.lastThreatDigest = dagCtx.threatDigest;
            driver.runningHeroScore += dagCtx.finalTickScoreDelta;
        };
        timeline.onStage = Callback<void(SceneStage)>(onStageHook, &driver);

        TimelineConfig cfg{};
        cfg.fixedDeltaSeconds = 0.01; // 100 Hz
        cfg.maxFrameDelta = 0.25;
        cfg.maxSubSteps = 4u;
        cfg.headless = true;

        FixedArray<uint64_t, kTotalTicks> activeFrameUs;
        uint32_t activeFrameCount = 0u;
        uint64_t lastCommittedTick = 0u;
        uint64_t trajectoryHash = kFnvOffsetBasis64;

        for (uint32_t frame = 0; frame < kTotalFrames; ++frame) {
            const bool isPausedFrame =
                (frame >= kPauseStartAfterTick) && (frame < kPauseStartAfterTick + kPausedFrameCount);
            const bool isResumeGuardFrame = (frame == kPauseStartAfterTick + kPausedFrameCount);
            const double dt = isPausedFrame ? 0.016 : 0.01;

            const uint64_t t0 = NowMicros();
            Result<void> frameRes = timeline.Frame(*world, dt, isPausedFrame, cfg);
            CHECK04_ASSERT(frameRes.IsOk());
            CHECK04_ASSERT(!driver.stageFailed);

            const uint64_t curTick = timeline.State().tick;
            if (isPausedFrame || isResumeGuardFrame) {
                // Paused frames and the first unpaused resume guard frame must not advance authoritative tick.
                CHECK04_ASSERT(curTick == kPauseStartAfterTick);
                CHECK04_ASSERT(curTick == lastCommittedTick);
                continue;
            }

            CHECK04_ASSERT(curTick == lastCommittedTick + 1u);
            lastCommittedTick = curTick;

            // Owner-thread authoritative score commit via WorldManager Request/Complete lease.
            Result<Completion> reqRes = wm.Request({worldKey, handles.Data()[0]}, curTick);
            CHECK04_ASSERT(reqRes.IsOk());
            Completion comp = reqRes.Value();
            comp.score = driver.runningHeroScore;
            Result<void> compRes = wm.Complete(comp);
            CHECK04_ASSERT(compRes.IsOk());

            const uint64_t t1 = NowMicros();
            CHECK04_ASSERT(activeFrameCount < kTotalTicks);
            activeFrameUs[activeFrameCount++] = (t1 >= t0) ? (t1 - t0) : 0u;

            // Encode canonical SceneWorld snapshot + verify step-by-step equality against reference.
            Result<scene::Bytes> canonRes = scene::Canonical(*world, alloc);
            CHECK04_ASSERT(canonRes.IsOk());
            const scene::Bytes& bytes = canonRes.Value();

            if (refCanonicalCompare != nullptr) {
                const scene::Bytes& expectedBytes = refCanonicalCompare->Data()[curTick - 1u];
                Result<Optional<scene::Difference>> cmp = scene::Compare(expectedBytes.AsSpan(), bytes.AsSpan());
                CHECK04_ASSERT(cmp.IsOk());
                if (cmp.Value().HasValue()) {
                    const scene::Difference& diff = cmp.Value().Value();
                    fprintf(stderr,
                            "CHECK04_CANONICAL_MISMATCH tick=%llu field=%u index=%u expected=%llu actual=%llu\n",
                            static_cast<unsigned long long>(diff.tick), static_cast<unsigned>(diff.field),
                            diff.index, static_cast<unsigned long long>(diff.expected),
                            static_cast<unsigned long long>(diff.actual));
                    return false;
                }
            }

            const uint64_t sceneHash = Hash64(bytes.Data(), bytes.Size(), curTick);
            const uint64_t simHash = HashSimulationState(liveActors.AsSpan(), batchValues.AsSpan(),
                                                         sortedFacts.AsSpan(), driver.lastTickScoreDelta,
                                                         driver.lastThreatDigest);
            uint64_t combined = kFnvOffsetBasis64;
            FeedU64Le(combined, curTick);
            FeedU64Le(combined, sceneHash);
            FeedU64Le(combined, simHash);

            StepDigest sd{};
            sd.tick = curTick;
            sd.sceneHash = sceneHash;
            sd.simHash = simHash;
            sd.combinedHash = combined;
            sd.heroScore = world->Data(handles.Data()[0])->score;
            sd.aliveCount = world->Entities().AliveCount();
            sd.canonicalBytes = static_cast<uint32_t>(bytes.Size());
            report.steps[curTick - 1u] = sd;

            FeedU64Le(trajectoryHash, combined);

            if (refCanonicalOut != nullptr) {
                Result<scene::Bytes> refBytesRes = scene::Canonical(*world, refCanonicalAlloc);
                CHECK04_ASSERT(refBytesRes.IsOk());
                CHECK04_ASSERT(refCanonicalOut->TryPushBack(std::move(refBytesRes.Value())));
            }
        }

        CHECK04_ASSERT(lastCommittedTick == kTotalTicks);
        CHECK04_ASSERT(activeFrameCount == kTotalTicks);
        CHECK04_ASSERT(report.totalControlPumps == kTotalFrames);
        CHECK04_ASSERT(timeline.Confirmations() == 48u);
        CHECK04_ASSERT(report.structuralDestroys == 2u);
        CHECK04_ASSERT(report.structuralReparents == 4u);

        report.totalConfirmedInputs = timeline.Confirmations();
        report.finalHeroScore = world->Data(handles.Data()[0])->score;
        report.finalAliveCount = world->Entities().AliveCount();
        report.trajectoryHash = trajectoryHash;
        report.frameTiming = ComputeTimingStats(activeFrameUs.Data(), activeFrameCount, alloc);

        if (useScheduler) {
            CHECK04_ASSERT(report.schedulerDispatches == kTotalTicks * 2u);
            CHECK04_ASSERT(report.totalClaimed == report.totalReturned);
            CHECK04_ASSERT(report.totalClaimed == kTotalTicks * (kChunkCount + kDagNodeCount));
        } else {
            CHECK04_ASSERT(report.schedulerDispatches == 0u);
        }

        CHECK04_ASSERT(wm.Stop(worldKey).IsOk());
        if (useScheduler) {
            CHECK04_ASSERT(jobs.Stop());
        }
    }

    report.allocTotal = heap.TotalAllocationCount();
    report.freeTotal = heap.TotalDeallocationCount();
    report.leakCount = heap.ActiveCount();
    report.leakBytes = heap.ActiveBytes();
    CHECK04_ASSERT(heap.ActiveCount() == 0u);
    CHECK04_ASSERT(heap.ActiveBytes() == 0u);
    CHECK04_ASSERT(heap.FailureCount() == 0u);
    CHECK04_ASSERT(heap.CrossContextDeallocationCount() == 0u);
    CHECK04_ASSERT(heap.InvalidDeallocationCount() == 0u);
    return true;
}

// ============================================================================
// Suite B1: Slow Gameplay Batch + Batch::Cancel() Mid-Flight Drain & Zero Late Side Effects
// ============================================================================
[[nodiscard]] bool TestSlowBatchCancel(unsigned requestedWorkers) noexcept {
    HeapAllocator heap;
    unsigned actualWorkers = 0u;
    unsigned claimed = 0u;
    unsigned returned = 0u;
    uint32_t lateCompleted = 0u;
    {
        const AllocatorContext alloc = heap.Context();
        jobs::JobSystem jobs;
        CHECK04_ASSERT(jobs.Start(alloc, requestedWorkers).IsOk());
        actualWorkers = jobs.Workers();

        WorldManager wm(alloc, kSessionId + 10u, 1u);
        Result<WorldKey> wkRes = wm.Create(kWorldCapacity);
        CHECK04_ASSERT(wkRes.IsOk());
        const WorldKey wk = wkRes.Value();
        SceneWorld* world = wm.Find(wk);
        CHECK04_ASSERT(world != nullptr);

        Array<ActorState> actors(alloc);
        Array<EntityHandle> handles(alloc);
        Array<uint32_t> indices(alloc);
        CHECK04_ASSERT(scene::PrepareColumn(actors, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(handles, kActorCount));
        CHECK04_ASSERT(scene::PrepareColumn(indices, kActorCount));
        InitializeActors(actors.AsSpan());
        for (uint32_t i = 0; i < kActorCount; ++i) {
            indices.Data()[i] = i;
        }
        CHECK04_ASSERT(PopulateSceneWorld(*world, actors.AsSpan(), handles.AsSpan()));

        Result<scene::Bytes> beforeRes = scene::Canonical(*world, alloc);
        CHECK04_ASSERT(beforeRes.IsOk());

        Array<uint32_t> valuesOut(alloc);
        Array<jobs::Fact> factsOut(alloc);
        CHECK04_ASSERT(scene::PrepareColumn(valuesOut, kActorCount, kSentinelValue));
        CHECK04_ASSERT(scene::PrepareColumn(factsOut, kActorCount, kSentinelFact));

        struct SlowCancelCtx {
            jobs::JobSystem* jobs = nullptr;
            std::atomic<uint32_t> entered{0};
            std::atomic<uint32_t> cancelIssued{0};
            std::atomic<uint32_t> lateCompleted{0};
            std::atomic<uint32_t> observedCancelFlag{0};
            std::atomic<uint32_t> forbiddenSideEffectWrites{0};
            bool multiThreaded = false;
        };
        SlowCancelCtx ctx{};
        ctx.jobs = &jobs;
        ctx.multiThreaded = (actualWorkers > 0u);

        auto slowTransform = [](void* raw, unsigned chunkIdx, jobs::Chunk chunk, Span<const uint32_t> in,
                                Span<jobs::Output> out) -> Result<void> {
            SlowCancelCtx& c = *static_cast<SlowCancelCtx*>(raw);
            c.entered.fetch_add(1u, std::memory_order_acq_rel);
            if (c.multiThreaded) {
                const uint64_t waitStart = NowMicros();
                while (!c.cancelIssued.load(std::memory_order_acquire) && (NowMicros() - waitStart < 50000u)) {
                    YieldWorker();
                }
                if (c.jobs->CancellationRequested()) {
                    c.observedCancelFlag.fetch_add(1u, std::memory_order_relaxed);
                }
                // Deliberate stubborn late work finishing after cancel was requested.
                BusyWaitMicros(1500u);
            }
            for (unsigned i = 0; i < chunk.count; ++i) {
                out[i].value = in[i] ^ 0x55AA1234u;
                out[i].fact = jobs::Fact{99u, 1u, 1u, UINT64_C(1000) + in[i], chunkIdx};
            }
            c.lateCompleted.fetch_add(1u, std::memory_order_acq_rel);
            return {};
        };

        jobs::Batch batch(alloc);
        const jobs::Identity ticket{kSessionId + 10u, wk, 1u, 1u};
        CHECK04_ASSERT(batch.ParallelFor(jobs, ticket, indices.AsSpan(), kChunkCount, slowTransform, &ctx, kChunkGrain)
                           .IsOk());

        if (actualWorkers > 0u) {
            const uint64_t t0 = NowMicros();
            while (ctx.entered.load(std::memory_order_acquire) == 0u && (NowMicros() - t0 < 200000u)) {
                YieldWorker();
            }
            CHECK04_ASSERT(ctx.entered.load(std::memory_order_acquire) >= 1u);
            ctx.cancelIssued.store(1u, std::memory_order_release);
        } else {
            Result<bool> pumped = jobs.Pump(1u);
            CHECK04_ASSERT(pumped.IsOk());
            CHECK04_ASSERT(!pumped.Value());
        }

        Result<void> cancelRes = batch.Cancel();
        CHECK04_ASSERT(cancelRes.Code() == ErrorCode::Canceled);
        CHECK04_ASSERT(!jobs.Busy());

        const jobs::Metrics m = jobs.Last();
        claimed = m.claimed;
        returned = m.returned;
        lateCompleted = ctx.lateCompleted.load(std::memory_order_acquire);
        CHECK04_ASSERT(claimed == returned);
        CHECK04_ASSERT(claimed >= 1u);
        CHECK04_ASSERT(claimed < kChunkCount);
        CHECK04_ASSERT(lateCompleted == claimed);
        CHECK04_ASSERT(ctx.forbiddenSideEffectWrites.load(std::memory_order_relaxed) == 0u);

        // Attempting Finish after Cancel must fail cleanly and never touch caller buffers.
        Result<void> lateFinish = batch.Finish(ticket, valuesOut.AsSpan(), factsOut.AsSpan());
        CHECK04_ASSERT(lateFinish.Code() == ErrorCode::InvalidState);

        for (uint32_t i = 0; i < kActorCount; ++i) {
            CHECK04_ASSERT(valuesOut.Data()[i] == kSentinelValue);
            CHECK04_ASSERT(factsOut.Data()[i] == kSentinelFact);
        }

        // Authoritative SceneWorld must be byte-for-byte unchanged.
        Result<scene::Bytes> afterRes = scene::Canonical(*world, alloc);
        CHECK04_ASSERT(afterRes.IsOk());
        Result<Optional<scene::Difference>> cmp =
            scene::Compare(beforeRes.Value().AsSpan(), afterRes.Value().AsSpan());
        CHECK04_ASSERT(cmp.IsOk());
        CHECK04_ASSERT(!cmp.Value().HasValue());

        // Recovery: subsequent valid batch on the same JobSystem succeeds.
        Array<ActorState> candidate(alloc);
        CHECK04_ASSERT(scene::PrepareColumn(candidate, kActorCount));
        GameplayBatchContext recCtx{actors.Data(), candidate.Data(), kActorCount, 1u, 3, 42u};
        const jobs::Identity recTicket{kSessionId + 10u, wk, 2u, 2u};
        CHECK04_ASSERT(batch.ParallelFor(jobs, recTicket, indices.AsSpan(), kChunkCount, &GameplayChunkTransform,
                                         &recCtx, kChunkGrain)
                           .IsOk());
        CHECK04_ASSERT(batch.Finish(recTicket, valuesOut.AsSpan(), factsOut.AsSpan()).IsOk());
        CHECK04_ASSERT(valuesOut.Data()[0] != kSentinelValue);

        CHECK04_ASSERT(wm.Stop(wk).IsOk());
        CHECK04_ASSERT(jobs.Stop());
    }
    CHECK04_ASSERT(heap.ActiveCount() == 0u);
    CHECK04_ASSERT(heap.ActiveBytes() == 0u);
    printf("NEG_B1_BATCH_CANCEL req=%u workers=%u claimed=%u returned=%u late_completed=%u side_effects=0 leaks=0\n",
           requestedWorkers, actualWorkers, claimed, returned, lateCompleted);
    return true;
}

// ============================================================================
// Suite B2: Slow Task + WorldManager::Stop() + Slot Reuse + Late Result Rejection
// ============================================================================
[[nodiscard]] bool TestWorldStopAndLateCompletion(unsigned requestedWorkers) noexcept {
    HeapAllocator heap;
    unsigned actualWorkers = 0u;
    unsigned cancelClaimed = 0u;
    unsigned cancelReturned = 0u;
    {
        const AllocatorContext alloc = heap.Context();
        jobs::JobSystem jobs;
        CHECK04_ASSERT(jobs.Start(alloc, requestedWorkers).IsOk());
        actualWorkers = jobs.Workers();

        WorldManager wm(alloc, kSessionId + 20u, 1u);
        Result<WorldKey> w1Res = wm.Create(kWorldCapacity);
        CHECK04_ASSERT(w1Res.IsOk());
        const WorldKey w1Key = w1Res.Value();
        SceneWorld* w1 = wm.Find(w1Key);
        CHECK04_ASSERT(w1 != nullptr);

        Result<EntityHandle> h1Res = w1->Spawn(MakeActorUuid(0), Attributes{42, {}}, Transform2D::Identity());
        CHECK04_ASSERT(h1Res.IsOk());
        const EntityRef heroRef1{w1Key, h1Res.Value()};

        // Acquire immutable SnapshotReader and async Completion ticket for W1 before unloading.
        Result<SnapshotReader> snapRes = w1->ReadSnapshot();
        CHECK04_ASSERT(snapRes.IsOk());
        SnapshotReader snap1 = std::move(snapRes.Value());
        CHECK04_ASSERT(snap1.Rows().Size() == 1u);

        Result<Completion> req1Res = wm.Request(heroRef1, 1u);
        CHECK04_ASSERT(req1Res.IsOk());
        const Completion ticketC1 = req1Res.Value();

        jobs::Plan plan{};
        plan.count = 4u;
        for (unsigned i = 0; i < 4u; ++i) {
            plan.order[i] = i;
        }

        struct LateWorldCtx {
            const SnapshotReader* snap = nullptr;
            Completion base{};
            std::atomic<uint32_t> entered{0};
            std::atomic<uint32_t> allowFinish{0};
            std::atomic<uint32_t> releaseCount[4]{};
            int32_t computedLateScore = 0;
            bool multiThreaded = false;
        };
        LateWorldCtx ctx{};
        ctx.snap = &snap1;
        ctx.base = ticketC1;
        ctx.multiThreaded = (actualWorkers > 0u);

        auto slowWorldWork = [](void* raw, unsigned node) -> Result<void> {
            LateWorldCtx& c = *static_cast<LateWorldCtx*>(raw);
            c.entered.fetch_add(1u, std::memory_order_acq_rel);
            if (c.multiThreaded) {
                const uint64_t t0 = NowMicros();
                while (!c.allowFinish.load(std::memory_order_acquire) && (NowMicros() - t0 < 50000u)) {
                    YieldWorker();
                }
                BusyWaitMicros(1000u);
            }
            if (node == 0u) {
                // Worker safely reads immutable SnapshotReader (never raw SceneWorld*) and stages late score.
                const int32_t baseScore = c.snap->Rows()[0].data.score;
                c.computedLateScore = baseScore + 99999;
            }
            return {};
        };
        auto releaseNode = [](void* raw, unsigned node) {
            LateWorldCtx& c = *static_cast<LateWorldCtx*>(raw);
            c.releaseCount[node].fetch_add(1u, std::memory_order_relaxed);
        };

        const jobs::Identity w1JobId{kSessionId + 20u, w1Key, 1u, 1u};
        CHECK04_ASSERT(jobs.Submit(plan, w1JobId, slowWorldWork, &ctx, releaseNode).IsOk());

        if (actualWorkers > 0u) {
            const uint64_t t0 = NowMicros();
            while (ctx.entered.load(std::memory_order_acquire) == 0u && (NowMicros() - t0 < 200000u)) {
                YieldWorker();
            }
            CHECK04_ASSERT(ctx.entered.load(std::memory_order_acquire) >= 1u);
        } else {
            Result<bool> pumped = jobs.Pump(1u);
            CHECK04_ASSERT(pumped.IsOk());
        }

        // Stop W1 while slow job is in-flight, and immediately create replacement world W2 in the SAME slot!
        CHECK04_ASSERT(wm.Stop(w1Key).IsOk());
        CHECK04_ASSERT(wm.Find(w1Key) == nullptr);

        Result<WorldKey> w2Res = wm.Create(kWorldCapacity);
        CHECK04_ASSERT(w2Res.IsOk());
        const WorldKey w2Key = w2Res.Value();
        CHECK04_ASSERT((w2Key & 0xFFFFu) == (w1Key & 0xFFFFu)); // Same slot, incremented generation!
        CHECK04_ASSERT((w2Key >> 16u) == (w1Key >> 16u) + 1u);
        SceneWorld* w2 = wm.Find(w2Key);
        CHECK04_ASSERT(w2 != nullptr);

        Result<EntityHandle> h2Res = w2->Spawn(MakeActorUuid(0), Attributes{77, {}}, Transform2D::Identity());
        CHECK04_ASSERT(h2Res.IsOk());
        const EntityRef heroRef2{w2Key, h2Res.Value()};

        Result<scene::Bytes> w2Before = scene::Canonical(*w2, alloc);
        CHECK04_ASSERT(w2Before.IsOk());

        // Let slow W1 worker finish; Wait with W2's Identity must revoke and return Canceled!
        ctx.allowFinish.store(1u, std::memory_order_release);
        const jobs::Identity w2JobId{kSessionId + 20u, w2Key, 1u, 1u};
        Result<void> waitRevoked = jobs.Wait(w2JobId);
        CHECK04_ASSERT(waitRevoked.Code() == ErrorCode::Canceled);
        CHECK04_ASSERT(!jobs.Busy());
        for (unsigned i = 0; i < 4u; ++i) {
            CHECK04_ASSERT(ctx.releaseCount[i].load(std::memory_order_relaxed) == 1u);
        }

        // Late completion from W1 arrives -> WorldManager::Complete MUST reject (InvalidHandle: old world)!
        Completion lateResult = ticketC1;
        lateResult.score = ctx.computedLateScore;
        CHECK04_ASSERT(lateResult.score == 100041);
        CHECK04_ASSERT(wm.Complete(lateResult).Code() == ErrorCode::InvalidHandle);

        // Forged completion targeting W2 with stale request/version -> MUST reject (StaleLease)!
        Completion forgedW2 = lateResult;
        forgedW2.ref = heroRef2;
        CHECK04_ASSERT(wm.Complete(forgedW2).Code() == ErrorCode::StaleLease);

        // Forged completion with wrong session -> MUST reject (CrossContext)!
        Completion wrongSession = lateResult;
        wrongSession.session = kSessionId + 999u;
        CHECK04_ASSERT(wm.Complete(wrongSession).Code() == ErrorCode::CrossContext);

        // Second sub-case: CancelAndDrain mid-flight on slow DAG -> release runs exactly once per claimed node.
        LateWorldCtx ctx2{};
        ctx2.snap = &snap1;
        ctx2.multiThreaded = (actualWorkers > 0u);
        CHECK04_ASSERT(jobs.Submit(plan, {kSessionId + 20u, w2Key, 2u, 1u}, slowWorldWork, &ctx2, releaseNode).IsOk());
        if (actualWorkers > 0u) {
            const uint64_t t0 = NowMicros();
            while (ctx2.entered.load(std::memory_order_acquire) == 0u && (NowMicros() - t0 < 200000u)) {
                YieldWorker();
            }
            ctx2.allowFinish.store(1u, std::memory_order_release);
        } else {
            CHECK04_ASSERT(jobs.Pump(1u).IsOk());
        }
        Result<void> drained = jobs.CancelAndDrain();
        CHECK04_ASSERT(drained.Code() == ErrorCode::Canceled);
        const jobs::Metrics m2 = jobs.Last();
        cancelClaimed = m2.claimed;
        cancelReturned = m2.returned;
        CHECK04_ASSERT(cancelClaimed == cancelReturned);
        unsigned totalReleases = 0u;
        for (unsigned i = 0; i < 4u; ++i) {
            const unsigned rc = ctx2.releaseCount[i].load(std::memory_order_relaxed);
            CHECK04_ASSERT(rc <= 1u);
            totalReleases += rc;
        }
        CHECK04_ASSERT(totalReleases == cancelClaimed);

        // Verify W2 state & canonical wire bytes are 100% unpolluted (score still 77).
        CHECK04_ASSERT(w2->Data(heroRef2.local)->score == 77);
        Result<scene::Bytes> w2After = scene::Canonical(*w2, alloc);
        CHECK04_ASSERT(w2After.IsOk());
        Result<Optional<scene::Difference>> cmp =
            scene::Compare(w2Before.Value().AsSpan(), w2After.Value().AsSpan());
        CHECK04_ASSERT(cmp.IsOk());
        CHECK04_ASSERT(!cmp.Value().HasValue());

        // SnapshotReader from stopped W1 remained valid through drain, now release & stop W2.
        CHECK04_ASSERT(snap1.Rows()[0].data.score == 42);
        snap1 = SnapshotReader{};
        CHECK04_ASSERT(wm.Stop(w2Key).IsOk());
        CHECK04_ASSERT(jobs.Stop());
    }
    CHECK04_ASSERT(heap.ActiveCount() == 0u);
    CHECK04_ASSERT(heap.ActiveBytes() == 0u);
    printf("NEG_B2_WORLD_STOP req=%u workers=%u cancel_claimed=%u cancel_returned=%u w2_polluted=0 leaks=0\n",
           requestedWorkers, actualWorkers, cancelClaimed, cancelReturned);
    return true;
}

// ============================================================================
// Suite B3: Mid-Chunk Failure + Slow Sibling Drain + Input-Order First Error + Zero Half-Commit
// ============================================================================
[[nodiscard]] bool TestMidChunkFailureWithSlowSibling(unsigned requestedWorkers) noexcept {
    HeapAllocator heap;
    unsigned actualWorkers = 0u;
    uint32_t reportedPos = 0u;
    unsigned claimed = 0u;
    unsigned returned = 0u;
    {
        const AllocatorContext alloc = heap.Context();
        jobs::JobSystem jobs;
        CHECK04_ASSERT(jobs.Start(alloc, requestedWorkers).IsOk());
        actualWorkers = jobs.Workers();

        constexpr uint32_t kSmallN = 96u; // 3 chunks of 32: chunk 0 (slow OK), chunk 1 (delayed fail), chunk 2 (fast fail)
        Array<uint32_t> inputs(alloc);
        Array<uint32_t> valuesOut(alloc);
        Array<jobs::Fact> factsOut(alloc);
        CHECK04_ASSERT(scene::PrepareColumn(inputs, kSmallN));
        CHECK04_ASSERT(scene::PrepareColumn(valuesOut, kSmallN, kSentinelValue));
        CHECK04_ASSERT(scene::PrepareColumn(factsOut, kSmallN, kSentinelFact));
        for (uint32_t i = 0; i < kSmallN; ++i) {
            inputs.Data()[i] = i + 1u;
        }

        struct FaultCtx {
            std::atomic<uint32_t> entered{0};
            std::atomic<uint32_t> slowDone{0};
            bool waitAll3 = false;
        };
        FaultCtx fctx{};
        fctx.waitAll3 = (actualWorkers >= 3u);

        auto faultTransform = [](void* raw, unsigned chunkIdx, jobs::Chunk chunk, Span<const uint32_t> in,
                                 Span<jobs::Output> out) -> Result<void> {
            FaultCtx& c = *static_cast<FaultCtx*>(raw);
            c.entered.fetch_add(1u, std::memory_order_acq_rel);
            if (c.waitAll3) {
                const uint64_t t0 = NowMicros();
                while (c.entered.load(std::memory_order_acquire) < 3u && (NowMicros() - t0 < 50000u)) {
                    YieldWorker();
                }
            }
            if (chunkIdx == 2u) {
                return Error{ErrorCode::InvalidState, "Check04", "fast fail chunk 2", chunkIdx};
            }
            if (chunkIdx == 1u) {
                if (c.waitAll3) {
                    BusyWaitMicros(2000u);
                }
                return Error{ErrorCode::InvalidState, "Check04", "earlier input fail chunk 1", chunkIdx};
            }
            if (c.waitAll3) {
                BusyWaitMicros(4000u);
            }
            for (unsigned i = 0; i < chunk.count; ++i) {
                out[i].value = in[i] * 7u;
                out[i].fact = jobs::Fact{1u, 1u, 1u, in[i], 0u};
            }
            c.slowDone.fetch_add(1u, std::memory_order_acq_rel);
            return {};
        };

        jobs::Batch batch(alloc);
        const jobs::Identity ticket{kSessionId + 30u, UINT64_C(0x10001), 1u, 1u};
        CHECK04_ASSERT(batch.ParallelFor(jobs, ticket, inputs.AsSpan(), 3u, faultTransform, &fctx, 32u).IsOk());
        Result<void> fin = batch.Finish(ticket, valuesOut.AsSpan(), factsOut.AsSpan());
        CHECK04_ASSERT(!fin.IsOk());
        CHECK04_ASSERT(fin.Code() == ErrorCode::InvalidState);

        reportedPos = fin.GetError().position;
        const jobs::Metrics m = jobs.Last();
        claimed = m.claimed;
        returned = m.returned;
        CHECK04_ASSERT(claimed == returned);
        if (actualWorkers >= 3u) {
            // Chunk 2 failed first in wall time, chunk 0 was slow, yet reported error MUST be chunk 1 (input order).
            CHECK04_ASSERT(reportedPos == 1u);
            CHECK04_ASSERT(claimed == 3u);
            CHECK04_ASSERT(fctx.slowDone.load(std::memory_order_acquire) == 1u);
        } else if (actualWorkers == 0u) {
            // Inline runs 0, 1 -> fails at 1 and skips 2.
            CHECK04_ASSERT(reportedPos == 1u);
            CHECK04_ASSERT(claimed == 2u);
        } else {
            CHECK04_ASSERT(reportedPos == 1u || reportedPos == 2u);
        }

        // Zero half-batch publication into caller output buffers.
        for (uint32_t i = 0; i < kSmallN; ++i) {
            CHECK04_ASSERT(valuesOut.Data()[i] == kSentinelValue);
            CHECK04_ASSERT(factsOut.Data()[i] == kSentinelFact);
        }
        CHECK04_ASSERT(jobs.Stop());
    }
    CHECK04_ASSERT(heap.ActiveCount() == 0u);
    CHECK04_ASSERT(heap.ActiveBytes() == 0u);
    printf("NEG_B3_MID_FAIL req=%u workers=%u first_err_pos=%u claimed=%u returned=%u half_commit=0 leaks=0\n",
           requestedWorkers, actualWorkers, reportedPos, claimed, returned);
    return true;
}

// ============================================================================
// Suite B4: DAG Assembly Cycle Rejection & Deterministic Write-Write Conflict Ordering
// ============================================================================
[[nodiscard]] bool TestDagCycleAndConflict() noexcept {
    static const StringView kAfterScore[] = {"Score"};
    static const StringView kAfterMotion[] = {"Motion"};
    static const StringView kAfterCollision[] = {"Collision"};
    const jobs::System cyclic[3] = {
        {"Motion", 1u, Stage::FixedUpdate, 0u, {0u, 1u, 0u, 0u}, Span<const StringView>(kAfterScore, 1u)},
        {"Collision", 2u, Stage::FixedUpdate, 0u, {1u, 2u, 0u, 0u}, Span<const StringView>(kAfterMotion, 1u)},
        {"Score", 3u, Stage::FixedUpdate, 0u, {2u, 4u, 0u, 0u}, Span<const StringView>(kAfterCollision, 1u)},
    };
    jobs::Chain diag{};
    Result<jobs::Plan> cycRes = jobs::Compile(Span<const jobs::System>(cyclic, 3u), diag, false);
    CHECK04_ASSERT(!cycRes.IsOk());
    CHECK04_ASSERT(cycRes.Code() == ErrorCode::CyclicDependency);
    CHECK04_ASSERT(diag.size >= 3u);

    // Reverse descriptor order for conflicting writers: stableId 70 listed before stableId 60.
    const jobs::System conflict[2] = {
        {"ScoreAccumB", 70u, Stage::FixedUpdate, 0u, {0u, kCompScore, 0u, 0u}, {}},
        {"ScoreAccumA", 60u, Stage::FixedUpdate, 0u, {0u, kCompScore, 0u, 0u}, {}},
    };
    jobs::Chain diag2{};
    Result<jobs::Plan> confRes = jobs::Compile(Span<const jobs::System>(conflict, 2u), diag2, false);
    CHECK04_ASSERT(confRes.IsOk());
    const jobs::Plan& p = confRes.Value();
    CHECK04_ASSERT(p.Valid());
    // Index 1 (stableId 60) MUST precede Index 0 (stableId 70), and node 0 requires node 1.
    CHECK04_ASSERT(p.order[0] == 1u);
    CHECK04_ASSERT(p.order[1] == 0u);
    CHECK04_ASSERT((p.requiresMask[0] & (uint32_t{1} << 1u)) != 0u);

    printf("NEG_B4_DAG_ASSEMBLY cycle_code=%u diag_len=%u conflict_order=%u->%u\n",
           static_cast<unsigned>(cycRes.Code()), diag.size, p.order[0], p.order[1]);
    return true;
}

// ============================================================================
// Suite B5: 20-Cycle Rapid Start/Run/Cancel/Stop Reclamation Stress (0 Leaks)
// ============================================================================
[[nodiscard]] bool TestReclaimLifecycle() noexcept {
    constexpr unsigned kCycles = 20u;
#if NOVA_CHECK04_MT
    const unsigned workerPlan[5] = {0u, 1u, 2u, 4u, 7u};
    const unsigned planCount = 5u;
#else
    const unsigned workerPlan[1] = {0u};
    const unsigned planCount = 1u;
#endif
    uint64_t totalAllocs = 0u;
    uint64_t totalFrees = 0u;
    for (unsigned c = 0; c < kCycles; ++c) {
        const unsigned req = workerPlan[c % planCount];
        HeapAllocator heap;
        {
            const AllocatorContext alloc = heap.Context();
            jobs::JobSystem jobs;
            CHECK04_ASSERT(jobs.Start(alloc, req).IsOk());

            WorldManager wm(alloc, kSessionId + 100u + c, 1u);
            Result<WorldKey> wkRes = wm.Create(256u);
            CHECK04_ASSERT(wkRes.IsOk());
            SceneWorld* w = wm.Find(wkRes.Value());
            CHECK04_ASSERT(w != nullptr);

            for (uint32_t e = 0; e < 32u; ++e) {
                CHECK04_ASSERT(w->Spawn(MakeActorUuid(e), Attributes{static_cast<int32_t>(e), {}},
                                        Transform2D::Translation(Vec2(static_cast<float>(e), 0.0f)))
                                   .IsOk());
            }
            CHECK04_ASSERT(w->Refresh().IsOk());

            Array<uint32_t> vals(alloc);
            CHECK04_ASSERT(scene::PrepareColumn(vals, 128u));
            for (uint32_t i = 0; i < 128u; ++i) {
                vals.Data()[i] = i;
            }
            auto noop = [](void*, unsigned, jobs::Chunk ch, Span<const uint32_t> in,
                           Span<jobs::Output> out) -> Result<void> {
                for (unsigned i = 0; i < ch.count; ++i) {
                    out[i].value = in[i] + 1u;
                    out[i].fact = jobs::Fact{1u, 1u, 1u, in[i], 0u};
                }
                return {};
            };
            jobs::Batch batch(alloc);
            CHECK04_ASSERT(batch.ParallelFor(jobs, {kSessionId + 100u + c, wkRes.Value(), 1u, 1u}, vals.AsSpan(), 4u,
                                             noop, nullptr, 32u)
                               .IsOk());
            (void)batch.Cancel();
            CHECK04_ASSERT(!jobs.Busy());
            CHECK04_ASSERT(wm.Stop(wkRes.Value()).IsOk());
            CHECK04_ASSERT(jobs.Stop());
        }
        CHECK04_ASSERT(heap.ActiveCount() == 0u);
        CHECK04_ASSERT(heap.ActiveBytes() == 0u);
        totalAllocs += heap.TotalAllocationCount();
        totalFrees += heap.TotalDeallocationCount();
    }
    CHECK04_ASSERT(totalAllocs == totalFrees);
    printf("NEG_B5_RECLAIM cycles=%u allocs=%llu frees=%llu leaks=0\n", kCycles,
           static_cast<unsigned long long>(totalAllocs), static_cast<unsigned long long>(totalFrees));
    return true;
}

void PrintRunReport(const char* modeLabel, const RunReport& r) noexcept {
    printf("MODE_SUMMARY mode=%s scheduled=%u req=%u workers=%u dispatches=%llu claimed=%llu returned=%llu "
           "stolen=%llu sleeps=%llu peak_ready=%u pumps=%llu confirmed=%llu destroys=%u reparents=%u "
           "final_score=%d final_alive=%u traj_hash=%016llx p50_us=%llu p95_us=%llu mean_us=%llu max_us=%llu "
           "total_us=%llu allocs=%llu frees=%llu leaks=%llu leak_bytes=%llu\n",
           modeLabel, r.useScheduler ? 1u : 0u, r.requestedWorkers, r.actualWorkers,
           static_cast<unsigned long long>(r.schedulerDispatches),
           static_cast<unsigned long long>(r.totalClaimed), static_cast<unsigned long long>(r.totalReturned),
           static_cast<unsigned long long>(r.totalStolen), static_cast<unsigned long long>(r.totalSleeps),
           r.peakReady, static_cast<unsigned long long>(r.totalControlPumps),
           static_cast<unsigned long long>(r.totalConfirmedInputs), r.structuralDestroys, r.structuralReparents,
           r.finalHeroScore, r.finalAliveCount, static_cast<unsigned long long>(r.trajectoryHash),
           static_cast<unsigned long long>(r.frameTiming.p50Us),
           static_cast<unsigned long long>(r.frameTiming.p95Us),
           static_cast<unsigned long long>(r.frameTiming.meanUs),
           static_cast<unsigned long long>(r.frameTiming.maxUs),
           static_cast<unsigned long long>(r.frameTiming.totalUs),
           static_cast<unsigned long long>(r.allocTotal), static_cast<unsigned long long>(r.freeTotal),
           static_cast<unsigned long long>(r.leakCount), static_cast<unsigned long long>(r.leakBytes));
}

void PrintStepDigests(const char* modeLabel, const RunReport& r) noexcept {
    for (uint32_t i = 0; i < kTotalTicks; ++i) {
        const StepDigest& s = r.steps[i];
        printf("STEP_DIGEST mode=%s tick=%llu scene_hash=%016llx sim_hash=%016llx combined=%016llx "
               "score=%d alive=%u bytes=%u\n",
               modeLabel, static_cast<unsigned long long>(s.tick),
               static_cast<unsigned long long>(s.sceneHash), static_cast<unsigned long long>(s.simHash),
               static_cast<unsigned long long>(s.combinedHash), s.heroScore, s.aliveCount, s.canonicalBytes);
    }
}

[[nodiscard]] bool VerifyStepDigestsEqual(const RunReport& ref, const RunReport& cur, const char* label) noexcept {
    for (uint32_t i = 0; i < kTotalTicks; ++i) {
        const StepDigest& a = ref.steps[i];
        const StepDigest& b = cur.steps[i];
        if (a.tick != b.tick || a.sceneHash != b.sceneHash || a.simHash != b.simHash ||
            a.combinedHash != b.combinedHash || a.heroScore != b.heroScore || a.aliveCount != b.aliveCount ||
            a.canonicalBytes != b.canonicalBytes) {
            fprintf(stderr, "CHECK04_STEP_DIVERGENCE mode=%s tick=%llu ref=%016llx cur=%016llx\n", label,
                    static_cast<unsigned long long>(a.tick), static_cast<unsigned long long>(a.combinedHash),
                    static_cast<unsigned long long>(b.combinedHash));
            return false;
        }
    }
    return ref.trajectoryHash == cur.trajectoryHash;
}

} // namespace

int main() {
    printf("CHECK04_ENV target=%s hw_threads=%u actors=%u chunks=%u ticks=%u paused_frames=%u dag_nodes=%u "
           "foundation=%s\n",
#if NOVA_CHECK04_MT
           "native_x64",
#else
           "wasm32_inline",
#endif
           HardwareThreads(), kActorCount, kChunkCount, kTotalTicks, kPausedFrameCount, kDagNodeCount,
           FoundationVersionTag());

    // Capture full canonical wire bytes per tick from the workers=0 inline scheduled reference.
    HeapAllocator refHeap;
    RunReport inlineRef{};
    bool allOk = true;
    {
        Array<scene::Bytes> refCanonical(refHeap.Context());
        if (!refCanonical.Reserve(kTotalTicks)) {
            fprintf(stderr, "CHECK04_FAIL: reserve refCanonical\n");
            return 1;
        }

        // 1) Scheduled inline reference (workers=0).
        if (!RunGameplayTrajectory(true, 0u, &refCanonical, refHeap.Context(), nullptr, inlineRef)) {
            return 1;
        }
        PrintRunReport("sched_w0", inlineRef);
        PrintStepDigests("sched_w0", inlineRef);

        // 2) Separate non-scheduler baseline (direct loop, 0 JobSystem calls) for explicit comparison.
        RunReport baselineReport{};
        if (!RunGameplayTrajectory(false, 0u, nullptr, AllocatorContext{}, &refCanonical, baselineReport)) {
            return 1;
        }
        if (!VerifyStepDigestsEqual(inlineRef, baselineReport, "no_scheduler")) {
            return 1;
        }
        PrintRunReport("no_scheduler", baselineReport);

#if NOVA_CHECK04_MT
        // 3) Native multi-worker matrix: 1, 2, 4, 7 workers compared tick-by-tick against sched_w0.
        struct ModeSpec {
            unsigned req;
            const char* name;
        };
        const ModeSpec specs[4] = {
            {1u, "sched_w1"},
            {2u, "sched_w2"},
            {4u, "sched_w4"},
            {7u, "sched_w7"},
        };
        for (unsigned i = 0; i < 4u; ++i) {
            RunReport r{};
            if (!RunGameplayTrajectory(true, specs[i].req, nullptr, AllocatorContext{}, &refCanonical, r)) {
                return 1;
            }
            if (!VerifyStepDigestsEqual(inlineRef, r, specs[i].name)) {
                return 1;
            }
            PrintRunReport(specs[i].name, r);
        }
#endif
    }
    if (refHeap.ActiveCount() != 0u || refHeap.ActiveBytes() != 0u) {
        fprintf(stderr, "CHECK04_FAIL: refHeap leaks=%llu bytes=%llu\n",
                static_cast<unsigned long long>(refHeap.ActiveCount()),
                static_cast<unsigned long long>(refHeap.ActiveBytes()));
        return 1;
    }

    // 4) Counterexample suites (slow task cancel, World::Stop late completion, mid-chunk fail, DAG checks, reclaim).
#if NOVA_CHECK04_MT
    const unsigned negReqs[5] = {0u, 1u, 2u, 4u, 7u};
    const unsigned negCount = 5u;
#else
    const unsigned negReqs[1] = {0u};
    const unsigned negCount = 1u;
#endif
    for (unsigned i = 0; i < negCount; ++i) {
        if (!TestSlowBatchCancel(negReqs[i])) {
            allOk = false;
            break;
        }
        if (!TestWorldStopAndLateCompletion(negReqs[i])) {
            allOk = false;
            break;
        }
        if (!TestMidChunkFailureWithSlowSibling(negReqs[i])) {
            allOk = false;
            break;
        }
    }
    if (!allOk || !TestDagCycleAndConflict() || !TestReclaimLifecycle()) {
        return 1;
    }

    printf("CHECK04_ALL_PASS traj_hash=%016llx final_score=%d final_alive=%u leaks=0\n",
           static_cast<unsigned long long>(inlineRef.trajectoryHash), inlineRef.finalHeroScore,
           inlineRef.finalAliveCount);
    return 0;
}
