#include "soak_harness.hpp"

namespace {

using namespace nova;
using namespace nova::soak;

constexpr double kFixedDtSec = 1.0 / 60.0;
constexpr float kFixedDtF = 1.0f / 60.0f;
constexpr asset::AssetKey kHeroTexKey{UINT64_C(0x5501), asset::AssetType::Texture, 0u};

// ============================================================================
// Helper: Bundle Binder for Real Multi-Scene BundleRuntime Switching
// ============================================================================

struct SoakBundleBinder {
    rhi::NullDevice* device = nullptr;
    uint32_t bindCalls = 0;

    template <class T>
    static Result<asset::ReadLease> LoadAndPublish(asset::Mount& m, const asset::BundleEntry& entry,
                                                   Span<const uint8_t> bytes) noexcept {
        auto req = m.Assets().Load<T>(entry.key, MakeAssetContent(1u, bytes));
        if (!req) {
            return req.GetError();
        }
        auto comp = m.Assets().Complete(req.Value().subscription.ticket, bytes);
        if (!comp) {
            return comp.GetError();
        }
        auto pub = m.Assets().Publish(req.Value().subscription.ticket);
        if (!pub) {
            return pub.GetError();
        }
        return m.Assets().Acquire(req.Value().handle);
    }

    static Result<asset::ReadLease> Bind(void* ctx, asset::Mount& m, const asset::BundleEntry& entry) noexcept {
        auto& self = *static_cast<SoakBundleBinder*>(ctx);
        ++self.bindCalls;
        if (entry.key.type == asset::AssetType::Script) {
            return LoadAndPublish<asset::Script>(m, entry, ByteSpan(kScriptBytes));
        }
        if (entry.key.type == asset::AssetType::Scene) {
            const bool isA = (m.Registry().GameId() == "soak.scene_a");
            auto sp = m.World().Spawn(EntityUUID{10u, isA ? 1u : 2u}, Attributes{isA ? 100 : 200, {}},
                                      Transform2D::Translation(Vec2{isA ? 12.0f : 24.0f, 8.0f}));
            if (!sp) {
                return sp.GetError();
            }
            return LoadAndPublish<asset::Scene>(m, entry, ByteSpan(kSceneBytes));
        }
        if (entry.key.type == asset::AssetType::Texture) {
            auto rb = m.Visual().Rebuild(*self.device);
            if (!rb) {
                return rb.GetError();
            }
            const Span<const uint8_t> pix =
                (m.Registry().GameId() == "soak.scene_a") ? ByteSpan(kTexturePixelsV1) : ByteSpan(kTexturePixelsV2);
            auto vr = m.Visual().RequestTexture(entry.key, MakeAssetContent(1u, pix));
            if (!vr) {
                return vr.GetError();
            }
            auto comp = m.Assets().Complete(vr.Value().request.subscription.ticket, pix);
            if (!comp) {
                return comp.GetError();
            }
            auto pub = m.Assets().Publish(vr.Value().request.subscription.ticket);
            if (!pub) {
                return pub.GetError();
            }
            return m.Assets().Acquire(vr.Value().request.handle);
        }
        const Span<const uint8_t> blob =
            (m.Registry().GameId() == "soak.scene_a") ? ByteSpan(kBlobBytesA) : ByteSpan(kBlobBytesB);
        return LoadAndPublish<asset::Blob>(m, entry, blob);
    }

    static Result<void> Finalize(void* ctx, asset::Mount& m) noexcept {
        auto& self = *static_cast<SoakBundleBinder*>(ctx);
        auto up = m.Visual().Upload();
        if (!up) {
            return up.GetError();
        }
        self.device->CompleteAllSubmissions();
        return m.Visual().Finish(up.Value());
    }

    asset::Binder Hooks() noexcept { return asset::Binder{this, &SoakBundleBinder::Bind, &SoakBundleBinder::Finalize}; }
};

// ============================================================================
// S1: Long-Running Deterministic 10,000 Fixed-Tick Runtime Slice
// ============================================================================

struct S1State {
    SoakMemoryLedger* ledger = nullptr;
    SceneWorld* world = nullptr;
    input::InputRouter* router = nullptr;
    input::DeviceId keyboard{};
    vfx::VfxSystem* vfx = nullptr;
    SoakVfxCollector* quadCollector = nullptr;
    SoakVfxCollector* trailCollector = nullptr;
    vfx::CompiledEmitter trailEmitter{};
    vfx::CompiledEmitter burstEmitter{};
    vfx::EffectInstanceHandle heroTrail{};
    vfx::EffectInstanceHandle transientFx{};
    asset::AssetManager* assets = nullptr;
    asset::Hydration* hydration = nullptr;
    rhi::NullDevice* device = nullptr;
    i18n::LocalizationServer* loc = nullptr;
    diag::DiagnosticsServer* diagServer = nullptr;
    diag::CpuProfiler* profiler = nullptr;
    diag::MemoryTagRegistry* memTags = nullptr;

    EntityHandle hero{};
    EntityHandle pet{};
    FixedArray<EntityHandle, 48> pool{};
    uint32_t poolCount = 0;
    Pcg32 rng{};
    uint64_t nextUuidLow = 100u;
    uint64_t totalSpawns = 0;
    uint64_t totalDestroys = 0;
    uint64_t totalStepEvents = 0;
    uint64_t totalInputEdges = 0;
    uint64_t totalTextureReloads = 0;
    uint64_t totalVfxRecycles = 0;
    int64_t scoreTotal = 0;
    uint64_t simDigest = UINT64_C(0x51A00001);
    Vec2 heroPos{0.0f, 0.0f};
    uint64_t inputDigest = UINT64_C(0x1122334455667788);
    uint64_t hudDigest = UINT64_C(0x8877665544332211);
    uint64_t timelineCmdSeq = 0;
    uint32_t texVersion = 1u;
    bool actionDown = false;
    uint64_t simStepCount = 0;
};

void S1OnStage(void* ctx, Stage stage) noexcept {
    auto& s = *static_cast<S1State*>(ctx);
    if (stage == Stage::FixedUpdate) {
        const uint64_t phase = s.simStepCount % 60u;
        if (phase == 10u || phase == 30u) {
            ++s.totalStepEvents;
            s.scoreTotal += (phase == 10u) ? 10 : 20;
            s.simDigest = Mix64(s.simDigest ^ (s.simStepCount << 8u) ^ phase);
        }
    } else if (stage == Stage::PostUpdate) {
        s.simDigest = Mix64(s.simDigest ^ static_cast<uint64_t>(s.world->Entities().AliveCount()));
    }
}

void S1ExecuteTick(void* ctx, float /*dt*/) noexcept {
    auto& s = *static_cast<S1State*>(ctx);
    ++s.simStepCount;
    const uint64_t tick = s.simStepCount;
    const uint64_t startNs = tick * UINT64_C(16666667);

    const diag::CpuScopeToken scope = s.profiler->BeginScope("s1.fixed_tick", tick, 1u, startNs, tick);
    SOAK_CHECK(scope.active);

    // 1. Periodic deterministic input via real InputRouter every tick
    const uint64_t hostUs = tick * UINT64_C(16667);
    if (tick % 1000u == 500u) {
        SOAK_OK(s.router->OnFocusLost(hostUs));
        s.actionDown = false;
    } else if (tick % 17u == 1u) {
        input::HostEvent ev{};
        ev.device = s.keyboard;
        ev.kind = s.actionDown ? input::EventKind::Up : input::EventKind::Down;
        ev.code = ((tick / 17u) % 2u == 0u) ? 32u : 69u;
        SOAK_OK(s.router->Collect(ev, hostUs));
        s.actionDown = !s.actionDown;
    }
    SOAK_OK(s.router->Pump());
    const input::ActionFrame* frame = SOAK_TAKE(s.router->Step(tick));
    SOAK_CHECK(frame != nullptr && frame->Tick() == tick);
    s.totalInputEdges += frame->Edges().Size();
    for (size_t i = 0; i < frame->Actions().Size(); ++i) {
        const input::ActionSnapshot& act = frame->Actions()[i];
        s.inputDigest = Mix64(s.inputDigest ^ act.action ^ (static_cast<uint64_t>(act.heldTicks) << 16u) ^
                              (act.justPressed ? 1u : 0u));
        if (act.justPressed) {
            s.scoreTotal += 5;
        }
    }

    // 2. Periodic Timeline external command submission (kept within InputLog 128-entry capacity: 80 cmds across 10k ticks)
    if (tick % 125u == 1u && s.timelineCmdSeq < 80u) {
        ++s.timelineCmdSeq;
        const ExternalCommand cmd{tick + 1u, 1u, s.timelineCmdSeq, static_cast<int32_t>((s.timelineCmdSeq % 7u) + 1u)};
        SOAK_OK(s.world->time.Submit(cmd));
    }

    // 3. Entity lifecycle churn: deterministic spawns + deferred destroys
    if (s.poolCount < 32u && (tick % 3u == 0u || s.poolCount < 16u)) {
        const uint32_t r = s.rng.NextU32();
        const float px = static_cast<float>(static_cast<int32_t>(r % 400u) - 200);
        const float py = static_cast<float>(static_cast<int32_t>((r >> 10u) % 240u) - 120);
        const int32_t sc = static_cast<int32_t>((r >> 20u) & 0xFFu);
        const EntityUUID id{UINT64_C(0x51000001), ++s.nextUuidLow};
        EntityHandle h = SOAK_TAKE(s.world->Spawn(id, Attributes{sc, {}}, Transform2D::Translation(Vec2{px, py})));
        if (s.poolCount % 4u == 0u) {
            SOAK_OK(s.world->SetParent(h, s.hero));
        }
        s.pool[s.poolCount++] = h;
        ++s.totalSpawns;
        s.scoreTotal += 1;
    }
    if (s.poolCount > 18u && (tick % 4u == 0u)) {
        const uint32_t victimIdx = s.rng.NextU32() % s.poolCount;
        const EntityHandle victim = s.pool[victimIdx];
        SOAK_OK(s.world->Destroy(EntityRef{s.world->Key(), victim}));
        s.pool[victimIdx] = s.pool[s.poolCount - 1u];
        --s.poolCount;
        ++s.totalDestroys;
    }

    // 4. Advance SceneWorld Timeline (runs Stage::First -> FixedUpdate -> Commit -> Refresh -> PostUpdate)
    SOAK_OK(s.world->time.StepFixedTicks(*s.world, 1u));

    // 5. Fixed-step deterministic hero trajectory update (universal clock, zero custom animation)
    {
        const float targetX = (tick % 240u < 120u) ? 64.0f : -64.0f;
        const float targetY = (tick % 180u < 90u) ? 32.0f : -32.0f;
        const float alpha = static_cast<float>(tick % 30u) / 30.0f;
        const float smooth = alpha * alpha * (3.0f - 2.0f * alpha);
        s.heroPos.x = s.heroPos.x + (targetX - s.heroPos.x) * (0.05f + 0.15f * smooth);
        s.heroPos.y = s.heroPos.y + (targetY - s.heroPos.y) * (0.05f + 0.15f * smooth);
        SOAK_OK(s.world->SetLocal(s.hero, Transform2D::Translation(s.heroPos)));
        SOAK_OK(s.world->Refresh());
    }

    // 6. VFX simulation: move hero trail emitter, step particles, periodically recycle burst emitter & extract
    const vfx::Vec3 heroPos{s.heroPos.x, s.heroPos.y, 0.0f};
    SOAK_OK(s.vfx->SetEffectTransform(s.heroTrail, heroPos));
    if (tick % 200u == 100u) {
        if (s.transientFx.IsValid() && s.vfx->IsAlive(s.transientFx)) {
            SOAK_OK(s.vfx->DestroyEffect(s.transientFx));
        }
        s.transientFx = SOAK_TAKE(s.vfx->SpawnEmitter(s.burstEmitter, s.world->Key(), heroPos));
        ++s.totalVfxRecycles;
    }
    SOAK_OK(s.vfx->StepFixed(1u, kFixedDtF));
    if (tick % 50u == 0u) {
        vfx::RenderExtractionContext extCtx{1u, s.world->Key(), tick, nullptr};
        SOAK_OK(s.vfx->Extract(extCtx));
    }

    // 7. Periodic Asset Hydration texture version reload & reclamation
    if (tick % 1000u == 0u) {
        ++s.texVersion;
        const Span<const uint8_t> pix = (s.texVersion % 2u == 0u) ? ByteSpan(kTexturePixelsV2) : ByteSpan(kTexturePixelsV1);
        auto req = SOAK_TAKE(s.hydration->RequestTexture(kHeroTexKey, MakeAssetContent(s.texVersion, pix)));
        SOAK_OK(s.assets->Complete(req.request.subscription.ticket, pix));
        SOAK_OK(s.assets->Publish(req.request.subscription.ticket));
        auto up = SOAK_TAKE(s.hydration->Upload());
        s.device->CompleteAllSubmissions();
        SOAK_OK(s.hydration->Finish(up));
        (void)s.assets->Reclaim(0u);
        ++s.totalTextureReloads;
    }

    // 8. Periodic localized HUD formatting (every 500 ticks)
    if (tick % 500u == 0u) {
        const i18n::LocArg locArgs[2] = {
            i18n::LocArg::FromInt("tick", static_cast<int64_t>(tick)),
            i18n::LocArg::FromInt("score", s.scoreTotal),
        };
        String hud = SOAK_TAKE(s.loc->Format("hud.status", Span<const i18n::LocArg>(locArgs, 2)));
        s.hudDigest = Mix64(s.hudDigest ^ Fnv1a64(hud.View()));
    }

    // 9. Deterministic Diagnostics telemetry (using deterministic integer microseconds, zero wall clock)
    const uint64_t simWorkUs = 450u + ((tick * 37u) % 250u);
    SOAK_CHECK(s.profiler->EndScope(scope, 1u, startNs + simWorkUs * 1000u) == ErrorCode::Ok);
    s.profiler->RecordFrameIntervalMs(tick, 16.666);
    SOAK_CHECK(s.diagServer->Counter(1u, 1) == ErrorCode::Ok);
    SOAK_CHECK(s.diagServer->Sample(2u, static_cast<double>(simWorkUs) / 1000.0) == ErrorCode::Ok);
}

class S1SoakPlugin final : public IPlugin {
public:
    explicit S1SoakPlugin(S1State* state) noexcept : m_state(state) {}

    StringView Name() const override { return "soak.s1.runtime"; }

    Result<void> Build(PluginContext& ctx) override {
        auto reg = ctx.Services().Register(m_state, ctx.Scope());
        if (!reg) {
            return reg;
        }
        return ctx.RegisterStageSystem(Stage::FixedUpdate, "s1.tick", Callback<void(float)>(&S1ExecuteTick, m_state), 0);
    }

private:
    S1State* m_state = nullptr;
};

struct S1Summary {
    uint32_t ticks = 0;
    uint64_t spawns = 0;
    uint64_t destroys = 0;
    uint32_t finalAlive = 0;
    uint64_t stepEvents = 0;
    uint64_t inputEdges = 0;
    uint64_t vfxParticlesExtracted = 0;
    uint64_t vfxRecycles = 0;
    uint64_t texReloads = 0;
    uint64_t peakBytes = 0;
    char digestHex[65]{};
};

S1Summary RunS1LongSoak(uint64_t seed, uint32_t totalTicks) noexcept {
    S1Summary summary{};
    summary.ticks = totalTicks;

    SoakMemoryLedger ledger;
    {
        // Platform + Kernel EngineApp
        pal::HeadlessHost host;
        EngineConfig appCfg{};
        appCfg.fixedDeltaSeconds = kFixedDtSec;
        appCfg.maxFrameDelta = 0.25;
        appCfg.maxSubSteps = 4;
        appCfg.headless = true;
        appCfg.workers = 0;

        // RHI NullDevice
        rhi::DeviceDesc devDesc{};
        devDesc.uploadRingBytes = 4096u;
        Unique<rhi::NullDevice> device = SOAK_TAKE(rhi::NullDevice::Create(ledger.Context(SoakDomain::Rhi), devDesc));

        // Scene WorldManager + World
        WorldManager worlds(ledger.Context(SoakDomain::Scene), UINT64_C(1));
        const WorldKey worldKey = SOAK_TAKE(worlds.Create(128u));
        SceneWorld* world = worlds.Find(worldKey);
        SOAK_CHECK(world != nullptr);

        ReplayHeader header{};
        header.hz = 60u;
        header.seed = seed;
        header.stream = UINT64_C(0x51535452);
        InputLog replayLog(header);
        SOAK_OK(world->time.Configure(header, replayLog, false));

        const EntityHandle hero =
            SOAK_TAKE(world->Spawn(EntityUUID{1u, 1u}, Attributes{1000, {}}, Transform2D::Translation(Vec2{0.0f, 0.0f})));
        const EntityHandle pet =
            SOAK_TAKE(world->Spawn(EntityUUID{1u, 2u}, Attributes{250, {}}, Transform2D::Translation(Vec2{8.0f, -4.0f})));
        SOAK_OK(world->SetParent(pet, hero));
        SOAK_OK(world->Refresh());

        // InputRouter + ActionMap + ScreenAdapter
        camera::ScreenAdapter screen;
        camera::ScreenAdapterConfig scfg{};
        scfg.designWidth = 640.0f;
        scfg.designHeight = 360.0f;
        SOAK_OK(screen.Configure(scfg));
        camera::SurfaceMetrics sm{};
        sm.logicalWidth = 640u;
        sm.logicalHeight = 360u;
        sm.rawDpr = 1.0f;
        SOAK_OK(screen.CommitMetrics(sm));

        input::ActionMap actionMap = BuildSoakActionMap(ledger.Context(SoakDomain::Input));
        input::InputRouter router;
        SOAK_OK(router.Initialize(ledger.Context(SoakDomain::Input), input::InputScope{1u, worldKey, 0u}, actionMap));
        SOAK_OK(router.SetSurface(screen));
        const input::DeviceId kbd = SOAK_TAKE(router.Connect(input::DeviceKind::Keyboard, 1u));

        // VFX System
        vfx::VfxSystem vfxSys;
        SOAK_OK(vfxSys.Initialize(ledger.Context(SoakDomain::Vfx), rhi::NullDevice::NullCaps(), 32u));
        vfxSys.SetActiveWorld(worldKey, false);
        SoakVfxCollector quadOut(vfx::OutputType::CanvasQuad);
        SoakVfxCollector trailOut(vfx::OutputType::CanvasTrail);
        SOAK_OK(vfxSys.RegisterOutput(&quadOut));
        SOAK_OK(vfxSys.RegisterOutput(&trailOut));
        const vfx::CompiledEmitter trailEm = BuildSoakEmitter(1u, seed ^ UINT64_C(0x1111), true);
        const vfx::CompiledEmitter burstEm = BuildSoakEmitter(2u, seed ^ UINT64_C(0x2222), false);
        const vfx::EffectInstanceHandle heroTrail = SOAK_TAKE(vfxSys.SpawnEmitter(trailEm, worldKey, vfx::Vec3{0.0f, 0.0f, 0.0f}));

        // AssetManager + Hydration
        asset::AssetManager assets(ledger.Context(SoakDomain::Asset), asset::Domain{1u, 1u, worldKey});
        asset::Hydration hydration(ledger.Context(SoakDomain::Asset), assets);
        SOAK_OK(hydration.Rebuild(*device));
        auto initTexReq = SOAK_TAKE(hydration.RequestTexture(kHeroTexKey, MakeAssetContent(1u, ByteSpan(kTexturePixelsV1))));
        SOAK_OK(assets.Complete(initTexReq.request.subscription.ticket, ByteSpan(kTexturePixelsV1)));
        SOAK_OK(assets.Publish(initTexReq.request.subscription.ticket));
        auto initUp = SOAK_TAKE(hydration.Upload());
        device->CompleteAllSubmissions();
        SOAK_OK(hydration.Finish(initUp));

        // LocalizationServer
        i18n::LocalizationServer loc(ledger.Context(SoakDomain::Localization));
        SetupSoakLocalization(loc);

        // Diagnostics
        diag::DiagnosticsServer diagServer;
        SOAK_CHECK(diagServer.RegisterMetric(diag::MetricDesc{1u, diag::MetricKind::Counter, diag::MetricUnit::Count, "ticks"}) ==
                   ErrorCode::Ok);
        SOAK_CHECK(diagServer.RegisterMetric(
                       diag::MetricDesc{2u, diag::MetricKind::Histogram, diag::MetricUnit::Milliseconds, "tick_ms"}) ==
                   ErrorCode::Ok);
        diag::CpuProfiler profiler;
        profiler.SetOverflowPolicy(diag::RingOverflowPolicy::OverwriteOldest);
        diag::MemoryTagRegistry memTags;

        // Wire S1 state & EngineApp
        S1State state{};
        state.ledger = &ledger;
        state.world = world;
        state.router = &router;
        state.keyboard = kbd;
        state.vfx = &vfxSys;
        state.quadCollector = &quadOut;
        state.trailCollector = &trailOut;
        state.trailEmitter = trailEm;
        state.burstEmitter = burstEm;
        state.heroTrail = heroTrail;
        state.assets = &assets;
        state.hydration = &hydration;
        state.device = device.Get();
        state.loc = &loc;
        state.diagServer = &diagServer;
        state.profiler = &profiler;
        state.memTags = &memTags;
        state.hero = hero;
        state.pet = pet;
        state.rng.Seed(seed, UINT64_C(0x51535452));

        world->time.onStage = Callback<void(Stage)>(&S1OnStage, &state);

        EngineApp app(appCfg);
        SOAK_OK(app.Inject(host.Services()));
        DomainBoundAllocator& sceneAlloc = ledger.Allocator(SoakDomain::Scene);
        void* pluginMem = sceneAlloc.Allocate(sizeof(S1SoakPlugin), alignof(S1SoakPlugin));
        SOAK_CHECK(pluginMem != nullptr);
        S1SoakPlugin* rawPlugin = ::new (pluginMem) S1SoakPlugin(&state);
        Unique<IPlugin> plugin(
            rawPlugin,
            [](IPlugin* ptr, void* ctx) noexcept {
                auto* p = static_cast<S1SoakPlugin*>(ptr);
                p->~S1SoakPlugin();
                auto* alloc = static_cast<DomainBoundAllocator*>(ctx);
                SOAK_CHECK(alloc->Deallocate(p, sizeof(S1SoakPlugin), alignof(S1SoakPlugin)));
            },
            &sceneAlloc);
        SOAK_OK(app.AddPlugin(std::move(plugin)));
        SOAK_OK(app.Initialize());
        SOAK_CHECK(app.Published());

        // Step 10,000 fixed ticks in deterministic batches of 250
        constexpr uint32_t kBatch = 250u;
        uint32_t done = 0;
        while (done < totalTicks) {
            const uint32_t step = (totalTicks - done < kBatch) ? (totalTicks - done) : kBatch;
            SOAK_OK(app.StepFixedTicks(step));
            done += step;
        }
        SOAK_CHECK(app.CurrentTick() == totalTicks);
        SOAK_CHECK(world->time.State().tick == totalTicks);

        // Compute bit-exact SHA-256 final world state digest across ALL subsystems
        Sha256Stream sha;
        scene::Bytes canonicalScene = SOAK_TAKE(scene::Canonical(*world, ledger.Context(SoakDomain::Scene)));
        sha.UpdateU32(static_cast<uint32_t>(canonicalScene.Size()));
        sha.UpdateBytes(canonicalScene.Data(), canonicalScene.Size());

        sha.UpdateU64(state.simDigest);
        sha.UpdateFloatBits(state.heroPos.x);
        sha.UpdateFloatBits(state.heroPos.y);

        sha.UpdateU64(vfxSys.ComputeStateFingerprint(totalTicks));
        sha.UpdateU64(quadOut.Digest());
        sha.UpdateU64(trailOut.Digest());
        sha.UpdateU64(quadOut.TotalParticlesSeen());
        sha.UpdateU64(trailOut.TotalRibbonPointsSeen());

        sha.UpdateU64(state.inputDigest);
        sha.UpdateU64(state.totalInputEdges);
        sha.UpdateU64(state.hudDigest);

        const rhi::NormalizedTextureDesc texDesc = SOAK_TAKE(device->GetTextureDesc(hydration.Visual()));
        sha.UpdateU32(texDesc.extent.width);
        sha.UpdateU32(texDesc.extent.height);
        sha.UpdateU32(state.texVersion);

        const diag::MetricValue tickCountMetric = diagServer.QueryMetric(1u);
        const diag::MetricValue p95Metric = diagServer.QueryHistogramPercentile(2u, 95.0);
        SOAK_CHECK(tickCountMetric.IsAvailable() && static_cast<uint64_t>(tickCountMetric.value) == totalTicks);
        SOAK_CHECK(p95Metric.IsAvailable());
        sha.UpdateDoubleBits(tickCountMetric.value);
        sha.UpdateDoubleBits(p95Metric.value);
        sha.UpdateU64(state.totalSpawns);
        sha.UpdateU64(state.totalDestroys);
        sha.UpdateU64(state.totalStepEvents);
        sha.UpdateU64(static_cast<uint64_t>(state.scoreTotal));

        sha.FinalHex(summary.digestHex);

        summary.spawns = state.totalSpawns;
        summary.destroys = state.totalDestroys;
        summary.finalAlive = world->Entities().AliveCount();
        summary.stepEvents = state.totalStepEvents;
        summary.inputEdges = state.totalInputEdges;
        summary.vfxParticlesExtracted = quadOut.TotalParticlesSeen();
        summary.vfxRecycles = state.totalVfxRecycles;
        summary.texReloads = state.totalTextureReloads;
        summary.peakBytes = ledger.Accounting().Global().peakActiveBytes;

        // Clean teardown in deterministic order
        app.Shutdown();
        SOAK_CHECK(app.Stopped());
        SOAK_OK(worlds.Stop(worldKey));
        vfxSys.Shutdown();
        device->CompleteAllSubmissions();
        SOAK_CHECK(device->LiveBufferCount() == 0);
        SOAK_CHECK(host.heap.ActiveCount() == 0 && host.heap.ActiveBytes() == 0);
    }

    ledger.AssertAllClean();
    return summary;
}

// ============================================================================
// S2: 100-Round Full Restart, Pause/Resume, Scene Switch & Zero-Growth Soak
// ============================================================================

struct S2SampleRecord {
    uint32_t round = 0;
    DomainSnapshot liveSnap{};
    DomainSnapshot postTeardownSnap{};
    uint32_t liveEntities = 0;
    uint32_t liveVfx = 0;
};

struct S2Summary {
    uint32_t rounds = 0;
    uint64_t totalTicks = 0;
    uint64_t totalSceneSwitches = 0;
    uint64_t totalLocaleSwitches = 0;
    uint64_t totalLocaleRollbacks = 0;
    uint64_t r20SteadyBytes = 0;
    uint64_t r100SteadyBytes = 0;
    int64_t deltaSteadyBytes = 0;
    int64_t deltaSteadyBlocks = 0;
    uint64_t peakBytes = 0;
    char digestHex[65]{};
};

S2Summary RunS2LifecycleZeroGrowth(uint64_t seed, uint32_t totalRounds) noexcept {
    S2Summary summary{};
    summary.rounds = totalRounds;

    SoakMemoryLedger ledger;
    Sha256Stream overallSha;

    S2SampleRecord samples[16]{};
    uint32_t sampleCount = 0;

    {
        for (uint32_t round = 1u; round <= totalRounds; ++round) {
            DomainSnapshot liveSnap{};
            uint32_t liveEntitiesBeforeTeardown = 0;
            uint32_t liveVfxBeforeTeardown = 0;
            {
                pal::HeadlessHost host;
                EngineConfig cfg{};
                cfg.fixedDeltaSeconds = kFixedDtSec;
                cfg.maxFrameDelta = 0.25;
                cfg.maxSubSteps = 4;
                cfg.headless = true;
                cfg.workers = 0;

                rhi::DeviceDesc devDesc{};
                devDesc.uploadRingBytes = 4096u;
                Unique<rhi::NullDevice> device = SOAK_TAKE(rhi::NullDevice::Create(ledger.Context(SoakDomain::Rhi), devDesc));

                // 1. Mount scene A via BundleRuntime
                asset::BundleRuntime bundleRt(ledger.Context(SoakDomain::Asset), round);
                SoakBundleBinder binder{device.Get(), 0u};
                SOAK_OK(bundleRt.Prepare(kManifestSceneA));
                SOAK_OK(bundleRt.Bind(binder.Hooks()));
                SOAK_OK(bundleRt.AtomicCommit());
                SOAK_CHECK(bundleRt.Active() != nullptr);

                // 2. SceneWorld + Timeline + Input + VFX + Localization
                WorldManager worlds(ledger.Context(SoakDomain::Scene), round);
                const WorldKey wk = SOAK_TAKE(worlds.Create(64u));
                SceneWorld* world = worlds.Find(wk);
                SOAK_CHECK(world != nullptr);

                ReplayHeader rh{};
                rh.hz = 60u;
                rh.seed = seed ^ (static_cast<uint64_t>(round) * UINT64_C(0x9E3779B97F4A7C15));
                rh.stream = UINT64_C(0x52524F55);
                InputLog ilog(rh);
                SOAK_OK(world->time.Configure(rh, ilog, false));

                const EntityHandle hero = SOAK_TAKE(
                    world->Spawn(EntityUUID{2u, 1u}, Attributes{static_cast<int32_t>(round * 10u), {}},
                                 Transform2D::Translation(Vec2{4.0f, 6.0f})));
                SOAK_OK(world->Refresh());

                camera::ScreenAdapter screen;
                camera::ScreenAdapterConfig scfg{};
                scfg.designWidth = 640.0f;
                scfg.designHeight = 360.0f;
                SOAK_OK(screen.Configure(scfg));
                camera::SurfaceMetrics sm{};
                sm.logicalWidth = 640u;
                sm.logicalHeight = 360u;
                sm.rawDpr = 1.0f;
                SOAK_OK(screen.CommitMetrics(sm));

                input::ActionMap amap = BuildSoakActionMap(ledger.Context(SoakDomain::Input));
                input::InputRouter router;
                SOAK_OK(router.Initialize(ledger.Context(SoakDomain::Input), input::InputScope{round, wk, 0u}, amap));
                SOAK_OK(router.SetSurface(screen));
                const input::DeviceId kbd = SOAK_TAKE(router.Connect(input::DeviceKind::Keyboard, 1u));

                vfx::VfxSystem vfxSys;
                SOAK_OK(vfxSys.Initialize(ledger.Context(SoakDomain::Vfx), rhi::NullDevice::NullCaps(), 16u));
                vfxSys.SetActiveWorld(wk, false);
                SoakVfxCollector quadOut(vfx::OutputType::CanvasQuad);
                SoakVfxCollector trailOut(vfx::OutputType::CanvasTrail);
                SOAK_OK(vfxSys.RegisterOutput(&quadOut));
                SOAK_OK(vfxSys.RegisterOutput(&trailOut));
                const vfx::CompiledEmitter em = BuildSoakEmitter(10u, rh.seed, true);
                const vfx::EffectInstanceHandle fx = SOAK_TAKE(vfxSys.SpawnEmitter(em, wk, vfx::Vec3{4.0f, 6.0f, 0.0f}));

                i18n::LocalizationServer loc(ledger.Context(SoakDomain::Localization));
                SetupSoakLocalization(loc);
                SoakLocaleConsumer locConsumer;
                SOAK_OK(loc.AttachConsumer(1u, &locConsumer));

                // 3. Run 100 fixed ticks with deterministic entity churn (fixed exact steady-state population = 9)
                FixedArray<EntityHandle, 16> tempEnts{};
                uint32_t tempCount = 0;
                uint64_t roundSimDigest = UINT64_C(0x52A00001) ^ round;
                for (uint32_t step = 1u; step <= 100u; ++step) {
                    if (step % 10u == 1u) {
                        input::HostEvent he{};
                        he.device = kbd;
                        he.kind = ((step / 10u) % 2u == 0u) ? input::EventKind::Down : input::EventKind::Up;
                        he.code = 32u;
                        SOAK_OK(router.Collect(he, static_cast<uint64_t>(step) * 16667u));
                    }
                    SOAK_OK(router.Pump());
                    (void)SOAK_TAKE(router.Step(step));

                    if (tempCount < 8u) {
                        EntityHandle eh = SOAK_TAKE(world->Spawn(
                            EntityUUID{2u, 100u + step}, Attributes{static_cast<int32_t>(step), {}},
                            Transform2D::Translation(Vec2{static_cast<float>(step), 2.0f})));
                        tempEnts[tempCount++] = eh;
                    } else if (step % 5u == 0u) {
                        SOAK_OK(world->Destroy(EntityRef{wk, tempEnts[0]}));
                        for (uint32_t j = 1u; j < tempCount; ++j) {
                            tempEnts[j - 1u] = tempEnts[j];
                        }
                        --tempCount;
                    }

                    SOAK_OK(world->time.StepFixedTicks(*world, 1u));
                    const float phase = static_cast<float>(step % 30u) / 30.0f;
                    const Vec2 heroPos{20.0f * phase, 10.0f * phase};
                    SOAK_OK(world->SetLocal(hero, Transform2D::Translation(heroPos)));
                    roundSimDigest = Mix64(roundSimDigest ^ static_cast<uint64_t>(step));
                    SOAK_OK(vfxSys.SetEffectTransform(fx, vfx::Vec3{heroPos.x, heroPos.y, 0.0f}));
                    SOAK_OK(vfxSys.StepFixed(1u, kFixedDtF));
                    ++summary.totalTicks;
                }

                // Normalize temp population to exactly 8 entities before sampling so steady-state entity count is invariant
                while (tempCount < 8u) {
                    EntityHandle eh = SOAK_TAKE(world->Spawn(
                        EntityUUID{2u, 500u + tempCount}, Attributes{1, {}}, Transform2D::Translation(Vec2{1.0f, 1.0f})));
                    tempEnts[tempCount++] = eh;
                }
                SOAK_OK(world->Refresh());

                // 4. Pause -> verify frozen tick & input focus loss -> Resume transition (no catch-up) -> Active frame (+1 tick)
                host.NotifyPause(true);
                const uint64_t tickBeforePause = world->time.State().tick;
                SOAK_OK(world->time.Frame(*world, 0.05, true, cfg));
                SOAK_CHECK(world->time.State().tick == tickBeforePause);
                SOAK_OK(router.OnFocusLost(2000000u));
                host.NotifyPause(false);
                // First frame leaving pause discards pause-boundary dt (anti-catchup contract).
                SOAK_OK(world->time.Frame(*world, kFixedDtSec, false, cfg));
                SOAK_CHECK(world->time.State().tick == tickBeforePause);
                // Subsequent unpaused frame resumes fixed-step simulation (+1 tick).
                SOAK_OK(world->time.Frame(*world, kFixedDtSec, false, cfg));
                SOAK_CHECK(world->time.State().tick == tickBeforePause + 1u);
                ++summary.totalTicks;

                // 5. Scene switch (BundleRuntime A -> B) + VFX world switch + Partial texture reload
                SOAK_OK(bundleRt.Prepare(kManifestSceneB));
                SOAK_OK(bundleRt.Bind(binder.Hooks()));
                SOAK_OK(bundleRt.AtomicCommit());
                ++summary.totalSceneSwitches;
                const WorldKey sceneBWorld = bundleRt.Active()->World().Key();
                vfxSys.SetActiveWorld(sceneBWorld, true);
                SOAK_CHECK(vfxSys.ActiveInstanceCount() == 0u);
                const vfx::EffectInstanceHandle fxB = SOAK_TAKE(vfxSys.SpawnEmitter(em, sceneBWorld, vfx::Vec3{2.0f, 3.0f, 0.0f}));
                SOAK_OK(vfxSys.StepFixed(2u, kFixedDtF));
                SOAK_CHECK(vfxSys.IsAlive(fxB));

                // Partial reload on active mount's AssetManager + Hydration
                auto reloadReq = SOAK_TAKE(bundleRt.Active()->Visual().RequestTexture(
                    asset::AssetKey{3u, asset::AssetType::Texture, 0u}, MakeAssetContent(2u, ByteSpan(kTexturePixelsV1))));
                SOAK_OK(bundleRt.Active()->Assets().Complete(reloadReq.request.subscription.ticket, ByteSpan(kTexturePixelsV1)));
                SOAK_OK(bundleRt.Active()->Assets().Publish(reloadReq.request.subscription.ticket));
                auto reloadUp = SOAK_TAKE(bundleRt.Active()->Visual().Upload());
                device->CompleteAllSubmissions();
                SOAK_OK(bundleRt.Active()->Visual().Finish(reloadUp));
                (void)bundleRt.Active()->Assets().Reclaim(0u);

                // 6. Locale switch (en-US -> zh-CN -> rejected rollback -> en-US) + invalid CSV reload rejection
                SOAK_OK(loc.PointerGate().PointerDown(1u, loc.InteractionGeneration(), "btn.play"));
                SOAK_OK(loc.SetActiveLocale("zh-CN"));
                ++summary.totalLocaleSwitches;
                SOAK_CHECK(!loc.PointerGate().CaptureActive());
                SOAK_CHECK(locConsumer.AppliedGeneration() == loc.Generation());
                SOAK_CHECK(loc.LoadStringTable("zh-CN", kInvalidDupCsv, i18n::StringTableFormat::Csv).IsErr());

                locConsumer.RejectNextPrepare();
                SOAK_CHECK(loc.SetActiveLocale("en-US").IsErr());
                ++summary.totalLocaleRollbacks;
                SOAK_CHECK(loc.ActiveLocale().Tag() == "zh-CN");
                SOAK_OK(loc.SetActiveLocale("en-US"));
                ++summary.totalLocaleSwitches;

                // Capture in-round steady-state MemoryAccounting sample BEFORE teardown
                if (round % 10u == 0u) {
                    liveSnap = ledger.Capture();
                    liveEntitiesBeforeTeardown = world->Entities().AliveCount();
                    liveVfxBeforeTeardown = vfxSys.ActiveInstanceCount();
                }

                overallSha.UpdateU32(round);
                overallSha.UpdateU64(roundSimDigest);
                overallSha.UpdateU64(vfxSys.ComputeStateFingerprint(round));
                overallSha.UpdateU64(loc.Generation());

                // Full teardown of round
                loc.DetachConsumer(1u);
                SOAK_OK(worlds.Stop(wk));
                vfxSys.Shutdown();
                bundleRt.Rollback();
                device->CompleteAllSubmissions();
                SOAK_CHECK(host.heap.ActiveCount() == 0 && host.heap.ActiveBytes() == 0);
            }

            // Immediately after round teardown: every per-round domain MUST be exactly 0 bytes & 0 active blocks!
            ledger.AssertPerRoundDomainsClean();

            if (round % 10u == 0u && sampleCount < 16u) {
                S2SampleRecord& rec = samples[sampleCount++];
                rec.round = round;
                rec.liveSnap = liveSnap;
                rec.postTeardownSnap = ledger.Capture();
                rec.liveEntities = liveEntitiesBeforeTeardown;
                rec.liveVfx = liveVfxBeforeTeardown;

                printf("S2_SAMPLE round=%u live_bytes=%llu live_blocks=%llu post_bytes=%llu post_blocks=%llu "
                       "scene=%llu asset=%llu vfx=%llu loc=%llu input=%llu rhi=%llu "
                       "entities=%u vfx_inst=%u\n",
                       rec.round, static_cast<unsigned long long>(rec.liveSnap.globalActiveBytes),
                       static_cast<unsigned long long>(rec.liveSnap.totalActiveBlocks),
                       static_cast<unsigned long long>(rec.postTeardownSnap.globalActiveBytes),
                       static_cast<unsigned long long>(rec.postTeardownSnap.totalActiveBlocks),
                       static_cast<unsigned long long>(rec.liveSnap.activeBytes[static_cast<size_t>(SoakDomain::Scene)]),
                       static_cast<unsigned long long>(rec.liveSnap.activeBytes[static_cast<size_t>(SoakDomain::Asset)]),
                       static_cast<unsigned long long>(rec.liveSnap.activeBytes[static_cast<size_t>(SoakDomain::Vfx)]),
                       static_cast<unsigned long long>(rec.liveSnap.activeBytes[static_cast<size_t>(SoakDomain::Localization)]),
                       static_cast<unsigned long long>(rec.liveSnap.activeBytes[static_cast<size_t>(SoakDomain::Input)]),
                       static_cast<unsigned long long>(rec.liveSnap.activeBytes[static_cast<size_t>(SoakDomain::Rhi)]),
                       rec.liveEntities, rec.liveVfx);
            }
        }
    }

    // After all rounds are torn down, global live MUST be strictly 0!
    ledger.AssertAllClean();
    summary.peakBytes = ledger.Accounting().Global().peakActiveBytes;

    // Assert zero monotonic growth from round 20 to round 100 across every single domain
    const S2SampleRecord* r20 = nullptr;
    const S2SampleRecord* r100 = nullptr;
    for (uint32_t i = 0; i < sampleCount; ++i) {
        if (samples[i].round == 20u) {
            r20 = &samples[i];
        }
        if (samples[i].round == totalRounds) {
            r100 = &samples[i];
        }
    }
    if (r20 != nullptr && r100 != nullptr) {
        for (uint32_t i = 0; i < sampleCount; ++i) {
            if (samples[i].round < 20u) {
                continue;
            }
            for (size_t d = 0; d < SoakMemoryLedger::kDomainCount; ++d) {
                // Steady-state bytes & active blocks from round 20..100 must have zero growth (delta == 0)
                SOAK_CHECK(samples[i].liveSnap.activeBytes[d] == r20->liveSnap.activeBytes[d]);
                SOAK_CHECK(samples[i].liveSnap.activeBlocks[d] == r20->liveSnap.activeBlocks[d]);
            }
            SOAK_CHECK(samples[i].liveSnap.globalActiveBytes == r20->liveSnap.globalActiveBytes);
            SOAK_CHECK(samples[i].liveSnap.totalActiveBlocks == r20->liveSnap.totalActiveBlocks);
            SOAK_CHECK(samples[i].postTeardownSnap.globalActiveBytes == r20->postTeardownSnap.globalActiveBytes);
            SOAK_CHECK(samples[i].postTeardownSnap.totalActiveBlocks == r20->postTeardownSnap.totalActiveBlocks);
        }
        summary.r20SteadyBytes = r20->liveSnap.globalActiveBytes;
        summary.r100SteadyBytes = r100->liveSnap.globalActiveBytes;
        summary.deltaSteadyBytes = static_cast<int64_t>(r100->liveSnap.globalActiveBytes) -
                                   static_cast<int64_t>(r20->liveSnap.globalActiveBytes);
        summary.deltaSteadyBlocks = static_cast<int64_t>(r100->liveSnap.totalActiveBlocks) -
                                    static_cast<int64_t>(r20->liveSnap.totalActiveBlocks);
    }

    overallSha.FinalHex(summary.digestHex);
    return summary;
}

// ============================================================================
// S3: Device Rebuild & Stale GPU Ticket Recovery Parity
// ============================================================================

// Helper for S3-A: run 200-tick simulation with optional mid-run Hydration device rebuilds
uint64_t RunS3DeviceRebuildSim(SoakMemoryLedger& ledger, uint64_t seed, bool injectRebuilds,
                               uint32_t& outRebuildsDone, uint32_t& outStaleRejected) noexcept {
    WorldManager worlds(ledger.Context(SoakDomain::Scene), UINT64_C(30));
    const WorldKey wk = SOAK_TAKE(worlds.Create(64u));
    SceneWorld* world = worlds.Find(wk);
    SOAK_CHECK(world != nullptr);

    ReplayHeader rh{};
    rh.hz = 60u;
    rh.seed = seed;
    rh.stream = UINT64_C(0x53334131);
    InputLog ilog(rh);
    SOAK_OK(world->time.Configure(rh, ilog, false));

    const EntityHandle hero =
        SOAK_TAKE(world->Spawn(EntityUUID{3u, 1u}, Attributes{77, {}}, Transform2D::Translation(Vec2{16.0f, 24.0f})));
    SOAK_OK(world->Refresh());

    rhi::DeviceDesc ddesc{};
    ddesc.uploadRingBytes = 1024u;
    Unique<rhi::NullDevice> dev1 = SOAK_TAKE(rhi::NullDevice::Create(ledger.Context(SoakDomain::Rhi), ddesc));
    Unique<rhi::NullDevice> dev2 = SOAK_TAKE(rhi::NullDevice::Create(ledger.Context(SoakDomain::Rhi), ddesc));
    Unique<rhi::NullDevice> dev3 = SOAK_TAKE(rhi::NullDevice::Create(ledger.Context(SoakDomain::Rhi), ddesc));

    vfx::VfxSystem vfxSys;
    SOAK_OK(vfxSys.Initialize(ledger.Context(SoakDomain::Vfx), dev1->GetCaps(), 16u));
    vfxSys.SetActiveWorld(wk, false);
    const vfx::CompiledEmitter em = BuildSoakEmitter(30u, seed, true);
    const vfx::EffectInstanceHandle fx = SOAK_TAKE(vfxSys.SpawnEmitter(em, wk, vfx::Vec3{16.0f, 24.0f, 0.0f}));

    asset::AssetManager assets(ledger.Context(SoakDomain::Asset), asset::Domain{30u, 1u, wk});
    asset::Hydration hydration(ledger.Context(SoakDomain::Asset), assets);
    SOAK_OK(hydration.Rebuild(*dev1));
    auto r1 = SOAK_TAKE(hydration.RequestTexture(kHeroTexKey, MakeAssetContent(1u, ByteSpan(kTexturePixelsV1))));
    SOAK_OK(assets.Complete(r1.request.subscription.ticket, ByteSpan(kTexturePixelsV1)));
    SOAK_OK(assets.Publish(r1.request.subscription.ticket));
    auto up1 = SOAK_TAKE(hydration.Upload());
    dev1->CompleteAllSubmissions();
    SOAK_OK(hydration.Finish(up1));
    SOAK_CHECK(hydration.Visual().DeviceEpoch() == dev1->GetEpoch());

    diag::GpuTimestampCorrelator gpuCorr;

    for (uint32_t tick = 1u; tick <= 200u; ++tick) {
        SOAK_OK(world->time.StepFixedTicks(*world, 1u));
        SOAK_OK(world->SetLocal(hero, Transform2D::Translation(Vec2{16.0f + static_cast<float>(tick) * 0.5f, 24.0f})));
        SOAK_OK(world->Refresh());
        SOAK_OK(vfxSys.SetEffectTransform(fx, vfx::Vec3{16.0f + static_cast<float>(tick) * 0.5f, 24.0f, 0.0f}));
        SOAK_OK(vfxSys.StepFixed(1u, kFixedDtF));

        if (injectRebuilds && tick == 60u) {
            // Submit a pending GPU query & an in-flight texture upload, then trigger DeviceLost + Rebuild(dev2)
            SOAK_CHECK(gpuCorr.SubmitPass(tick, 1001u, "pass.main", 0u) == ErrorCode::Ok);
            auto r2 = SOAK_TAKE(hydration.RequestTexture(kHeroTexKey, MakeAssetContent(2u, ByteSpan(kTexturePixelsV2))));
            SOAK_OK(assets.Complete(r2.request.subscription.ticket, ByteSpan(kTexturePixelsV2)));
            SOAK_OK(assets.Publish(r2.request.subscription.ticket));

            // Inject transient submit failure first and verify recovery
            dev1->SimulateNextSubmitFailure(ErrorCode::InternalError);
            SOAK_CHECK(hydration.Upload().Code() == ErrorCode::InternalError);
            dev1->CompleteAllSubmissions();
            SOAK_OK(hydration.RequestTexture(kHeroTexKey, MakeAssetContent(2u, ByteSpan(kTexturePixelsV2))));
            auto inFlightOld = SOAK_TAKE(hydration.Upload());

            // Device loss + Rebuild to dev2 while dev1 is still alive
            dev1->SimulateDeviceLost(ErrorCode::DeviceLost);
            gpuCorr.OnDeviceLost(tick);
            SOAK_CHECK(gpuCorr.PendingCount() == 0u && gpuCorr.UnavailableSampleCount() >= 1u);

            SOAK_OK(hydration.Rebuild(*dev2));
            ++outRebuildsDone;
            const rhi::TextureHandle rebuiltPlaceholder = hydration.Visual();
            SOAK_CHECK(hydration.NeedsUpload());
            SOAK_CHECK(rebuiltPlaceholder.DeviceEpoch() == dev2->GetEpoch());

            // Lost device is retired & destroyed wholesale; Hydration must not issue calls against a lost device.
            SOAK_CHECK(dev1->IsLost());
            dev1.Reset();

            // Upload on dev2, reject stale ticket from dev1, accept new ticket on dev2
            dev2->CompleteAllSubmissions();
            auto newTicket = SOAK_TAKE(hydration.Upload());
            SOAK_CHECK(newTicket.gpu.epoch != inFlightOld.gpu.epoch);
            dev2->CompleteAllSubmissions();
            SOAK_CHECK(!hydration.Finish(inFlightOld));
            ++outStaleRejected;
            SOAK_CHECK(hydration.Visual() == rebuiltPlaceholder);
            SOAK_OK(hydration.Finish(newTicket));
            SOAK_CHECK(hydration.Visual().DeviceEpoch() == dev2->GetEpoch());
            SOAK_CHECK(SOAK_TAKE(dev2->GetTextureDesc(hydration.Visual())).extent.width == 2u);
            vfxSys.SetDeviceCaps(dev2->GetCaps());
        } else if (injectRebuilds && tick == 140u) {
            // Second mid-run device rebuild: dev2 -> dev3
            SOAK_OK(hydration.Rebuild(*dev3));
            ++outRebuildsDone;
            dev2->CompleteAllSubmissions();
            SOAK_CHECK(dev2->LiveTextureCount() == 0u && dev2->PendingDeferredCount() == 0u);
            dev3->CompleteAllSubmissions();
            auto t3 = SOAK_TAKE(hydration.Upload());
            dev3->CompleteAllSubmissions();
            SOAK_OK(hydration.Finish(t3));
            SOAK_CHECK(hydration.Visual().DeviceEpoch() == dev3->GetEpoch());
            vfxSys.SetDeviceCaps(dev3->GetCaps());
        }
    }

    // Compute pure gameplay + vfx hash (must be bit-identical with or without GPU device rebuild!)
    scene::Bytes canon = SOAK_TAKE(scene::Canonical(*world, ledger.Context(SoakDomain::Scene)));
    uint64_t fp = Fnv1a64(canon.Data(), canon.Size());
    fp = Mix64(fp ^ vfxSys.ComputeStateFingerprint(200u));

    SOAK_OK(worlds.Stop(wk));
    vfxSys.Shutdown();
    // Destroy Hydration before devices finish final drain
    SOAK_OK(hydration.Cancel());
    if (dev1) {
        dev1->CompleteAllSubmissions();
    }
    dev2->CompleteAllSubmissions();
    dev3->CompleteAllSubmissions();
    return fp;
}

struct S3Summary {
    uint32_t deviceRebuilds = 0;
    uint32_t staleGpuTicketsRejected = 0;
    bool rebuildGameplayParity = false;
    uint64_t peakBytes = 0;
    char digestHex[65]{};
};

S3Summary RunS3FaultRecovery(uint64_t seed) noexcept {
    S3Summary summary{};
    SoakMemoryLedger ledger;
    Sha256Stream sha;

    {
        // ---- S3: Hydration Device Rebuild Parity ----
        uint32_t dummyRebuilds = 0;
        uint32_t dummyStale = 0;
        const uint64_t controlFp = RunS3DeviceRebuildSim(ledger, seed, false, dummyRebuilds, dummyStale);
        const uint64_t rebuiltFp =
            RunS3DeviceRebuildSim(ledger, seed, true, summary.deviceRebuilds, summary.staleGpuTicketsRejected);
        SOAK_CHECK(controlFp == rebuiltFp);
        SOAK_CHECK(summary.deviceRebuilds == 2u && summary.staleGpuTicketsRejected == 1u);
        summary.rebuildGameplayParity = (controlFp == rebuiltFp);
        sha.UpdateU64(rebuiltFp);
        sha.UpdateU32(summary.deviceRebuilds);
    }

    ledger.AssertAllClean();
    summary.peakBytes = ledger.Accounting().Global().peakActiveBytes;
    sha.FinalHex(summary.digestHex);
    return summary;
}

uint64_t ParseHexU64(const char* s, uint64_t fallback) noexcept {
    if (s == nullptr || s[0] == '\0') {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long long val = strtoull(s, &end, 0);
    if (end == s || *end != '\0') {
        return fallback;
    }
    return static_cast<uint64_t>(val);
}

uint32_t ParseU32(const char* s, uint32_t fallback) noexcept {
    if (s == nullptr || s[0] == '\0') {
        return fallback;
    }
    char* end = nullptr;
    const unsigned long val = strtoul(s, &end, 10);
    if (end == s || *end != '\0' || val == 0ul) {
        return fallback;
    }
    return static_cast<uint32_t>(val);
}

} // namespace

int main(int argc, char** argv) {
    uint64_t seed = UINT64_C(0x20261215534F414B);
    uint32_t s1Ticks = 10000u;
    uint32_t s2Rounds = 100u;

    for (int i = 1; i + 1 < argc; ++i) {
        if (strcmp(argv[i], "--seed") == 0) {
            seed = ParseHexU64(argv[++i], seed);
        } else if (strcmp(argv[i], "--s1-ticks") == 0) {
            s1Ticks = ParseU32(argv[++i], s1Ticks);
        } else if (strcmp(argv[i], "--s2-rounds") == 0) {
            s2Rounds = ParseU32(argv[++i], s2Rounds);
        }
    }

    const S1Summary s1 = RunS1LongSoak(seed, s1Ticks);
    printf("SUITE_S1_LONG_SOAK ticks=%u spawns=%llu destroys=%llu final_alive=%u step_events=%llu "
           "input_edges=%llu vfx_extracted=%llu vfx_recycles=%llu tex_reloads=%llu "
           "peak_bytes=%llu sha256=%s\n",
           s1.ticks, static_cast<unsigned long long>(s1.spawns), static_cast<unsigned long long>(s1.destroys),
           s1.finalAlive, static_cast<unsigned long long>(s1.stepEvents),
           static_cast<unsigned long long>(s1.inputEdges), static_cast<unsigned long long>(s1.vfxParticlesExtracted),
           static_cast<unsigned long long>(s1.vfxRecycles),
           static_cast<unsigned long long>(s1.texReloads), static_cast<unsigned long long>(s1.peakBytes), s1.digestHex);

    const S2Summary s2 = RunS2LifecycleZeroGrowth(seed ^ UINT64_C(0x52525252), s2Rounds);
    printf("SUITE_S2_ZERO_GROWTH rounds=%u total_ticks=%llu scene_switches=%llu locale_switches=%llu "
           "locale_rollbacks=%llu r20_steady_bytes=%llu r100_steady_bytes=%llu delta_steady_bytes=%lld "
           "delta_steady_blocks=%lld peak_bytes=%llu exit_live_bytes=0 sha256=%s\n",
           s2.rounds, static_cast<unsigned long long>(s2.totalTicks),
           static_cast<unsigned long long>(s2.totalSceneSwitches),
           static_cast<unsigned long long>(s2.totalLocaleSwitches),
           static_cast<unsigned long long>(s2.totalLocaleRollbacks),
           static_cast<unsigned long long>(s2.r20SteadyBytes), static_cast<unsigned long long>(s2.r100SteadyBytes),
           static_cast<long long>(s2.deltaSteadyBytes), static_cast<long long>(s2.deltaSteadyBlocks),
           static_cast<unsigned long long>(s2.peakBytes), s2.digestHex);

    const S3Summary s3 = RunS3FaultRecovery(seed ^ UINT64_C(0x53535353));
    printf("SUITE_S3_FAULT_RECOVERY device_rebuilds=%u stale_gpu_rejected=%u rebuild_parity=%u "
           "peak_bytes=%llu exit_live_bytes=0 sha256=%s\n",
           s3.deviceRebuilds, s3.staleGpuTicketsRejected, s3.rebuildGameplayParity ? 1u : 0u,
           static_cast<unsigned long long>(s3.peakBytes), s3.digestHex);

    Sha256Stream overall;
    overall.UpdateString(s1.digestHex);
    overall.UpdateString(s2.digestHex);
    overall.UpdateString(s3.digestHex);
    char overallHex[65]{};
    overall.FinalHex(overallHex);

    printf("NOVA_SOAK_2D_LIFECYCLE_PASS checks=%llu failures=0 leaks=0 overall_sha256=%s\n",
           static_cast<unsigned long long>(gCheckCount), overallHex);
    return 0;
}
