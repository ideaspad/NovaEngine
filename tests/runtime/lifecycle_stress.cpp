// FUZZ-03: DeferredQueue / EventQueue saturation + zero-loss retry stress test,
// EngineApp / EffectScope / ServiceRegistry / EventCounterPlugin mid-build failure,
// pending-callback unload guard, OOM fault injection, and exact zero-leak accounting.
// Strict ADR-0012 no-STL compliance.

#include <input.hpp>
#include <runner.hpp>
#include <snapshot/snapshot.hpp>
#include <tick/timeline.hpp>
#include <world/world.hpp>

#include <math.h>
#include <new>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::runtime_stress {
namespace {

uint64_t g_checksPassed = 0;

constexpr uint64_t kSessionId = UINT64_C(0x57E55020261215);
constexpr unsigned kDeferredCap = 32;
constexpr unsigned kEventCap = 64;

// Instrumented IAllocator coupling Foundation's HeapAllocator with MemoryAccounting
// plus deterministic Nth-allocation OOM fault injection.
class TrackedAllocator final : public IAllocator {
public:
    TrackedAllocator(MemoryAccounting& accounting, MemoryDomainId domain) noexcept
        : m_accounting(accounting), m_domain(domain) {}

    [[nodiscard]] uint64_t InstanceId() const noexcept override {
        return m_heap.InstanceId();
    }

    [[nodiscard]] AllocatorContext Context() noexcept {
        return MakeAllocatorContext(*this);
    }

    void ArmFailAfter(uint32_t successfulBeforeFail) noexcept {
        m_failArmed = true;
        m_failCountdown = successfulBeforeFail;
    }

    void DisarmFail() noexcept {
        m_failArmed = false;
        m_failCountdown = 0;
    }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_failArmed) {
            if (m_failCountdown == 0) {
                m_failArmed = false;
                ++m_injectedFailures;
                (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                    ErrorCode::OutOfMemory);
                return nullptr;
            }
            --m_failCountdown;
        }
        void* ptr = m_heap.Allocate(sizeBytes, alignment);
        if (!ptr) {
            (void)m_accounting.OnAllocateFailed(m_domain, static_cast<uint64_t>(sizeBytes), alignment,
                                                ErrorCode::OutOfMemory);
            return nullptr;
        }
        (void)m_accounting.OnAllocate(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes));
        return ptr;
    }

    bool Deallocate(void* ptr, size_t sizeBytes, size_t alignment) noexcept override {
        const bool ok = m_heap.Deallocate(ptr, sizeBytes, alignment);
        if (ok) {
            (void)m_accounting.OnFree(m_domain, static_cast<uint64_t>(sizeBytes), static_cast<uint64_t>(sizeBytes));
        }
        return ok;
    }

    uint64_t ActiveCount() const noexcept {
        return m_heap.ActiveCount();
    }
    uint64_t ActiveBytes() const noexcept {
        return m_heap.ActiveBytes();
    }
    uint64_t TotalAllocs() const noexcept {
        return m_heap.TotalAllocationCount();
    }
    uint64_t TotalFrees() const noexcept {
        return m_heap.TotalDeallocationCount();
    }
    uint64_t InvalidDeallocs() const noexcept {
        return m_heap.InvalidDeallocationCount();
    }
    uint64_t CrossContextDeallocs() const noexcept {
        return m_heap.CrossContextDeallocationCount();
    }
    uint64_t InjectedFailures() const noexcept {
        return m_injectedFailures;
    }

private:
    HeapAllocator m_heap;
    MemoryAccounting& m_accounting;
    MemoryDomainId m_domain = kInvalidMemoryDomain;
    bool m_failArmed = false;
    uint32_t m_failCountdown = 0;
    uint64_t m_injectedFailures = 0;
};

template <class T, class... Args>
Unique<IPlugin> OwnTracked(TrackedAllocator& alloc, Args&&... args) {
    void* mem = alloc.Allocate(sizeof(T), alignof(T));
    if (!mem) {
        return {};
    }
    T* obj = ::new (mem) T(std::forward<Args>(args)...);
    return Unique<IPlugin>(
        obj,
        [](IPlugin* plugin, void* ctx) noexcept {
            T* typed = static_cast<T*>(plugin);
            typed->~T();
            (void)static_cast<TrackedAllocator*>(ctx)->Deallocate(typed, sizeof(T), alignof(T));
        },
        &alloc);
}

#define CHECK_TRUE(cond, msg)                                                                                          \
    do {                                                                                                               \
        if (!(cond)) {                                                                                                 \
            fprintf(stderr, "FAIL [%s:%d] %s\n", __FILE__, __LINE__, msg);                                             \
            return false;                                                                                              \
        }                                                                                                              \
        ++g_checksPassed;                                                                                              \
    } while (0)

struct StressStats {
    uint64_t deferredCycles = 0;
    uint64_t deferredCommandsCommitted = 0;
    uint64_t deferredOverflowsRejected = 0;
    uint64_t eventCycles = 0;
    uint64_t eventOverflowsRejected = 0;
    uint64_t lifecycleCycles = 0;
    uint64_t reinitCycles = 0;
    uint64_t midBuildFailuresRecovered = 0;
    uint64_t cancelUnwindsRecovered = 0;
    uint64_t unloadGuardsVerified = 0;
    uint64_t graphFaultsRejected = 0;
    uint64_t oomFaultsRecovered = 0;
    uint64_t refcountSnapshotsVerified = 0;
    uint64_t failStopRecovered = 0;
    uint64_t sealRollbacksVerified = 0;
    uint64_t deferredShutdownsVerified = 0;
    uint64_t timescaleChecksVerified = 0;
    uint64_t stepCheckpointsVerified = 0;
    uint64_t clockChecksVerified = 0;
    uint64_t inputChecksVerified = 0;
};

// ============================================================================
// Suite 1: DeferredQueue & EventQueue full-capacity saturation + zero-loss retry
// ============================================================================
bool RunQueueSaturationStress(TrackedAllocator& worldAlloc, StressStats& stats) {
    Pcg32 rng(UINT64_C(0xF00203DEFE00001), 99);
    WorldManager manager(worldAlloc.Context(), kSessionId, UINT64_C(0x100000001));

    // 1A. DeferredQueue saturation (32 cap), overflow rejection, bit-for-bit preservation, commit & retry.
    constexpr unsigned kCycles = 200;
    for (unsigned cycle = 0; cycle < kCycles; ++cycle) {
        Result<WorldKey> created = manager.Create();
        CHECK_TRUE(created.IsOk(), "WorldManager::Create in queue stress");
        const WorldKey wk = created.Value();
        SceneWorld* world = manager.Find(wk);
        CHECK_TRUE(world != nullptr, "WorldManager::Find");

        uint64_t destroyCbCount = 0;
        world->onDestroy = Callback<void(EntityUUID)>{
            [](void* ctx, EntityUUID) { ++(*static_cast<uint64_t*>(ctx)); }, &destroyCbCount};

        // Spawn 56 entities: 0..31 used for saturating batch, 32..47 for overflow probes, 48..55 for retry batch.
        FixedArray<EntityHandle, 56> handles;
        for (unsigned i = 0; i < 56; ++i) {
            Result<EntityHandle> h = world->Spawn({cycle + 1u, i + 1u}, {static_cast<int32_t>(i), {}});
            CHECK_TRUE(h.IsOk(), "Spawn in queue stress");
            handles[i] = h.Value();
        }

        // Fill DeferredQueue to exact capacity 32 with a deterministic mix of Destroy and valid DeferParent.
        FixedArray<StructuralCommand, kDeferredCap> snapshotExpected;
        unsigned expectedDestroyed = 0;
        // Keep entities 0..15 as potential Destroy targets, entities 16..31 as valid DeferParent targets
        // (parenting 16+k onto entity 48+k%8, which is NEVER destroyed in this batch).
        for (unsigned i = 0; i < kDeferredCap; ++i) {
            const bool doDestroy = (i < 16) || ((rng.NextU32() & 1u) == 0u && i < 24);
            if (doDestroy) {
                Result<void> res = world->Destroy({wk, handles[i]});
                CHECK_TRUE(res.IsOk(), "Destroy fill under capacity");
                ++expectedDestroyed;
            } else {
                const EntityHandle parent = handles[48 + (i % 8)];
                Result<void> res = world->DeferParent({wk, handles[i]}, {wk, parent});
                CHECK_TRUE(res.IsOk(), "DeferParent fill under capacity");
            }
            CHECK_TRUE(world->Pending().Size() == i + 1, "Pending size matches fill progress");
            snapshotExpected[i] = world->Pending()[i];
        }
        CHECK_TRUE(world->Pending().Size() == kDeferredCap, "DeferredQueue reached exact capacity 32");

        // Attempt 16 overflow writes (8 Destroy + 8 DeferParent) while full -> ALL must fail OutOfCapacity
        // and leave all 32 prior commands untouched and overflow entities NOT pending.
        for (unsigned ov = 0; ov < 16; ++ov) {
            const EntityHandle h = handles[32 + ov];
            Result<void> res = (ov < 8) ? world->Destroy({wk, h}) : world->DeferParent({wk, h}, {wk, handles[48]});
            CHECK_TRUE(!res && res.Code() == ErrorCode::OutOfCapacity, "Full DeferredQueue must reject with OutOfCapacity");
            if (ov < 8) {
                CHECK_TRUE(!world->Entities().Pending(h), "Rejected overflow Destroy must not mark entity Pending");
            }
            ++stats.deferredOverflowsRejected;
        }

        // Verify bit-for-bit integrity of all 32 previously queued commands.
        const Span<const StructuralCommand> pending = world->Pending();
        CHECK_TRUE(pending.Size() == kDeferredCap, "Pending size stayed 32 after overflows");
        for (unsigned i = 0; i < kDeferredCap; ++i) {
            CHECK_TRUE(pending[i].kind == snapshotExpected[i].kind && pending[i].subject == snapshotExpected[i].subject &&
                           pending[i].parent == snapshotExpected[i].parent &&
                           pending[i].sequence == snapshotExpected[i].sequence,
                       "Prior queued StructuralCommand mutated or lost after saturation");
        }

        // Commit the saturated batch -> all 32 commands must execute with zero loss.
        Result<void> commitRes = world->Commit();
        CHECK_TRUE(commitRes.IsOk(), "Commit after DeferredQueue saturation");
        CHECK_TRUE(world->Pending().IsEmpty(), "DeferredQueue empty after Commit");
        CHECK_TRUE(destroyCbCount == expectedDestroyed, "Exact destroy count matches queued Destroy commands");
        CHECK_TRUE(world->Entities().AliveCount() == 56 - expectedDestroyed, "AliveCount matches after Commit");
        stats.deferredCommandsCommitted += kDeferredCap;

        // Verify all 16 overflow targets survived untouched.
        for (unsigned ov = 0; ov < 16; ++ov) {
            CHECK_TRUE(world->Entities().IsAlive(handles[32 + ov]), "Overflow target must remain alive");
            const HierarchyComponent* hc = world->Tree().Get(handles[32 + ov]);
            CHECK_TRUE(hc != nullptr && !hc->parent.IsValid(), "Overflow DeferParent must not have applied");
        }

        // Verify all queued DeferParent commands actually took effect.
        for (unsigned i = 0; i < kDeferredCap; ++i) {
            if (snapshotExpected[i].kind == EditKind::Reparent) {
                const HierarchyComponent* hc = world->Tree().Get(snapshotExpected[i].subject);
                CHECK_TRUE(hc != nullptr && hc->parent == snapshotExpected[i].parent,
                           "Queued DeferParent command lost during saturation");
            }
        }

        // Immediate retry batch after Commit proves full queue recovery.
        for (unsigned ov = 0; ov < 8; ++ov) {
            Result<void> retryRes = world->Destroy({wk, handles[32 + ov]});
            CHECK_TRUE(retryRes.IsOk(), "Retry Destroy after Commit must succeed");
        }
        Result<void> retryCommit = world->Commit();
        CHECK_TRUE(retryCommit.IsOk(), "Retry Commit must succeed");
        CHECK_TRUE(destroyCbCount == expectedDestroyed + 8, "Retry batch destroy count exact");
        stats.deferredCommandsCommitted += 8;

        Result<void> stopped = manager.Stop(wk);
        CHECK_TRUE(stopped.IsOk(), "Stop world after queue cycle");
        ++stats.deferredCycles;
    }

    // 1B. EventQueue standalone saturation (64 cap) + ordering preservation + publish + retry.
    EventQueue eq;
    for (unsigned cycle = 0; cycle < 50; ++cycle) {
        const uint64_t tick = cycle + 1u;
        // Push 64 events in reverse sequence order so insertion sort is exercised.
        for (unsigned i = 0; i < kEventCap; ++i) {
            const uint64_t seq = kEventCap - i;
            SceneEvent ev{{tick, 1, 0, seq, 0}, static_cast<int32_t>(seq * 10u)};
            Result<void> p = eq.Push(ev);
            CHECK_TRUE(p.IsOk(), "EventQueue fill under capacity");
        }
        // Duplicate key rejected (full check comes first -> OutOfCapacity when full).
        for (unsigned ov = 0; ov < 8; ++ov) {
            SceneEvent extra{{tick, 1, 0, 1000u + ov, 0}, 999};
            Result<void> p = eq.Push(extra);
            CHECK_TRUE(!p && p.Code() == ErrorCode::OutOfCapacity, "Full EventQueue must reject with OutOfCapacity");
            ++stats.eventOverflowsRejected;
        }
        eq.Publish();
        const Span<const SceneEvent> published = eq.Read();
        CHECK_TRUE(published.Size() == kEventCap, "All 64 prior events preserved on Publish");
        for (unsigned i = 0; i < kEventCap; ++i) {
            CHECK_TRUE(published[i].key.sourceKey == i + 1u && published[i].amount == static_cast<int32_t>((i + 1u) * 10u),
                       "EventQueue ordering or payload corrupted after saturation");
        }
        ++stats.eventCycles;
    }

    // 1C. Decoupled Timeline Emit saturation stops step cleanly without publishing overflow.
    {
        Result<WorldKey> created = manager.Create();
        CHECK_TRUE(created.IsOk(), "Create world for Timeline EventQueue overflow");
        SceneWorld* world = manager.Find(created.Value());
        Timeline timeline(world->Allocator());
        struct EmitCtx {
            Timeline* timeline = nullptr;
            bool overflowRejected = false;
        } emitCtx{&timeline, false};
        timeline.onStage = Callback<void(SceneStage)>{
            [](void* ctx, SceneStage stage) {
                if (stage != SceneStage::FixedUpdate) {
                    return;
                }
                EmitCtx* c = static_cast<EmitCtx*>(ctx);
                for (unsigned i = 0; i < kEventCap; ++i) {
                    (void)c->timeline->Emit({{1, 2, 0, i + 1u, 0}, static_cast<int32_t>(i)});
                }
                Result<void> overflow = c->timeline->Emit({{1, 2, 0, 999, 0}, 1});
                c->overflowRejected = (!overflow && overflow.Code() == ErrorCode::OutOfCapacity);
            },
            &emitCtx};
        Result<void> stepRes = timeline.StepFixedTicks(*world, 1);
        CHECK_TRUE(!stepRes && emitCtx.overflowRejected && timeline.FailedTick() == 1,
                   "Timeline must halt tick on EventQueue OutOfCapacity");
        ++stats.eventOverflowsRejected;

        // 1D. WP-04 WorldManager multi-ticket concurrency (16 independent slots) + 2D component pool lifecycle.
        FixedArray<WorldTicket, WorldManager::kMaxWorldTicketsPerSlot> tickets{};
        for (uint32_t i = 0; i < WorldManager::kMaxWorldTicketsPerSlot; ++i) {
            Result<WorldTicket> t = manager.BeginWorldRequest(created.Value(), i + 1u);
            CHECK_TRUE(t.IsOk(), "BeginWorldRequest under 16-slot capacity");
            tickets[i] = t.Value();
        }
        CHECK_TRUE(manager.ActiveWorldTicketCount(created.Value()) == WorldManager::kMaxWorldTicketsPerSlot,
                   "ActiveWorldTicketCount must reach 16");
        CHECK_TRUE(manager.BeginWorldRequest(created.Value(), 99u).Code() == ErrorCode::OutOfCapacity,
                   "17th concurrent WorldTicket must fail OutOfCapacity");
        for (uint32_t i = 0; i < WorldManager::kMaxWorldTicketsPerSlot; ++i) {
            CHECK_TRUE(manager.ValidateWorldTicket(tickets[i]).IsOk(), "Concurrent WorldTicket remained valid");
        }
        CHECK_TRUE(manager.CancelWorldTicket(tickets[3]).IsOk() && !manager.ValidateWorldTicket(tickets[3]).IsOk(),
                   "CancelWorldTicket invalidates only canceled ticket");
        CHECK_TRUE(manager.ConsumeWorldTicket(tickets[0]).IsOk() &&
                       manager.ActiveWorldTicketCount(created.Value()) == WorldManager::kMaxWorldTicketsPerSlot - 2u,
                   "ConsumeWorldTicket decrements active ticket count");

        CHECK_TRUE(world->Reserve2DComponents(8).IsOk(), "Reserve2DComponents");
        Result<EntityHandle> eh = world->Spawn({900, 1}, {5, {}}, Transform2D::Translation({1.0f, 2.0f}));
        CHECK_TRUE(eh.IsOk(), "Spawn 2D test entity");
        MetaComponent meta{};
        meta.kind = 3u;
        Sprite2DComponent spr{};
        spr.textureAssetId = 123u;
        EntityPropsComponent props{};
        props.hp = 50;
        CHECK_TRUE(world->SetMeta(eh.Value(), meta).IsOk() && world->SetSprite2D(eh.Value(), spr).IsOk() &&
                       world->SetEntityProps(eh.Value(), props).IsOk() && world->CapturePrevTransforms().IsOk(),
                   "Populate 2D component pools");
        CHECK_TRUE(world->Destroy({created.Value(), eh.Value()}).IsOk() && world->Commit().IsOk(),
                   "Destroy & Commit 2D entity");
        CHECK_TRUE(world->MetaPool().Size() == 0 && world->Sprite2DPool().Size() == 0 &&
                       world->EntityPropsPool().Size() == 0 && world->PrevTransform2DPool().Size() == 0,
                   "2D component pools auto-retired on entity destroy");
        CHECK_TRUE(manager.Stop(created.Value()).IsOk(), "Stop timeline test world");
    }

    return true;
}

// ============================================================================
// Suite 2: EngineApp / EffectScope / ServiceRegistry / EventCounterPlugin stress
// ============================================================================
struct ProbeServiceA {
    int id = 1;
};
struct ProbeServiceB {
    int id = 2;
};

struct PluginTelemetry {
    int32_t livePluginInstances = 0;
    int32_t livePayloadBuffers = 0;
    uint32_t disposeLog[32]{};
    unsigned disposeCount = 0;
    uint32_t stageCalls = 0;
    uint32_t eventCalls = 0;

    void ResetLog() {
        disposeCount = 0;
    }
    void RecordDispose(uint32_t tag) {
        if (disposeCount < 32) {
            disposeLog[disposeCount++] = tag;
        }
    }
};

enum class PluginFaultMode : uint8_t {
    None = 0,
    FailAfterRegister = 1,
    CancelStartup = 2,
};

struct OwnedPayload {
    TrackedAllocator* alloc = nullptr;
    void* ptr = nullptr;
    size_t bytes = 0;
    PluginTelemetry* telemetry = nullptr;
    uint32_t tag = 0;
};

void ReleasePayloadCleanup(void* ctx) {
    OwnedPayload* p = static_cast<OwnedPayload*>(ctx);
    if (p->telemetry) {
        p->telemetry->RecordDispose(p->tag);
    }
    if (p->ptr && p->alloc) {
        (void)p->alloc->Deallocate(p->ptr, p->bytes, 16);
        p->ptr = nullptr;
        if (p->telemetry) {
            --p->telemetry->livePayloadBuffers;
        }
    }
}

template <class ServiceT>
class FaultablePlugin final : public IPlugin {
public:
    FaultablePlugin(StringView name, Span<const StringView> deps, StringName eventId, TrackedAllocator& alloc,
                    PluginTelemetry& telemetry, PluginFaultMode* faultControl, uint32_t baseTag)
        : m_name(name),
          m_depCount(deps.Size() <= 2 ? static_cast<unsigned>(deps.Size()) : 2u),
          m_eventId(eventId),
          m_alloc(alloc),
          m_telemetry(telemetry),
          m_faultControl(faultControl),
          m_baseTag(baseTag) {
        for (unsigned i = 0; i < m_depCount; ++i) {
            m_deps[i] = deps[i];
        }
        ++m_telemetry.livePluginInstances;
    }

    ~FaultablePlugin() override {
        --m_telemetry.livePluginInstances;
    }

    StringView Name() const override {
        return m_name;
    }
    Span<const StringView> Dependencies() const override {
        return {m_deps, m_depCount};
    }

    Result<void> Build(PluginContext& ctx) override {
        // Verify EventCounter service can be resolved during assembly if depended upon.
        if (m_depCount > 0) {
            m_counter = ctx.Services().Find<headless::EventCounterPlugin>();
            if (!m_counter) {
                return Error{ErrorCode::MissingDependency, "Stress", "EventCounter service missing"};
            }
        }
        // Allocate a real heap buffer tracked via EffectScope cleanup.
        void* buf = m_alloc.Allocate(128, 16);
        if (!buf) {
            return Error{ErrorCode::OutOfMemory, "Stress", "plugin payload"};
        }
        memset(buf, 0xAB, 128);
        ++m_telemetry.livePayloadBuffers;
        m_payload = OwnedPayload{&m_alloc, buf, 128, &m_telemetry, m_baseTag};

        Result<void> trackRes = ctx.Scope().Track(Callback<void()>{&ReleasePayloadCleanup, &m_payload});
        if (!trackRes) {
            ReleasePayloadCleanup(&m_payload);
            return trackRes;
        }
        Result<void> svcRes = ctx.Services().Register(&m_service, ctx.Scope());
        if (!svcRes) {
            return svcRes;
        }
        Result<void> stageRes = ctx.RegisterStageSystem(
            Stage::FixedUpdate, m_name,
            Callback<void(float)>{[](void* c, float) { ++static_cast<PluginTelemetry*>(c)->stageCalls; }, &m_telemetry},
            static_cast<int32_t>(m_baseTag));
        if (!stageRes) {
            return stageRes;
        }
        Result<void> evtRes = ctx.SubscribeControlEvent(
            m_eventId, Callback<void(Span<const uint8_t>)>{
                           [](void* c, Span<const uint8_t>) { ++static_cast<PluginTelemetry*>(c)->eventCalls; },
                           &m_telemetry});
        if (!evtRes) {
            return evtRes;
        }
        const PluginFaultMode mode = m_faultControl ? *m_faultControl : PluginFaultMode::None;
        if (mode == PluginFaultMode::FailAfterRegister) {
            return Error{ErrorCode::InternalError, "Stress", "injected mid-build failure"};
        }
        if (mode == PluginFaultMode::CancelStartup) {
            ctx.CancelStartup();
        }
        return {};
    }

    void Shutdown(PluginContext&) override {
        ++shutdownCount;
    }

    unsigned shutdownCount = 0;

private:
    StringView m_name;
    StringView m_deps[2]{};
    unsigned m_depCount = 0;
    StringName m_eventId;
    TrackedAllocator& m_alloc;
    PluginTelemetry& m_telemetry;
    PluginFaultMode* m_faultControl = nullptr;
    uint32_t m_baseTag = 0;
    ServiceT m_service{};
    OwnedPayload m_payload{};
    headless::EventCounterPlugin* m_counter = nullptr;
};

class GraphDummyPlugin final : public IPlugin {
public:
    GraphDummyPlugin(StringView name, StringView dep) : m_name(name), m_dep(dep), m_hasDep(!dep.IsEmpty()) {}
    StringView Name() const override {
        return m_name;
    }
    Span<const StringView> Dependencies() const override {
        return m_hasDep ? Span<const StringView>(&m_dep, 1) : Span<const StringView>{};
    }
    Result<void> Build(PluginContext&) override {
        return {};
    }

private:
    StringView m_name;
    StringView m_dep;
    bool m_hasDep = false;
};

bool RunPluginLifecycleStress(TrackedAllocator& pluginAlloc, TrackedAllocator& worldAlloc,
                              MemoryAccounting& accounting, StressStats& stats) {
    PluginTelemetry telemetry;
    StringInternTable names(pluginAlloc.Context());
    StringName pulseEvent;
    CHECK_TRUE(names.TryIntern("StressPulse", pulseEvent), "Intern StressPulse");

    // 2A. Repeated Create -> Mid-Build Fail -> Retry -> Pending-Callback Guard -> Shutdown cycles.
    constexpr unsigned kCycles = 200;
    for (unsigned cycle = 0; cycle < kCycles; ++cycle) {
        pal::HeadlessHost host;
        pal::PlatformHostServices services = host.Services();
        services.memory = &pluginAlloc;

        Unique<EngineApp> app =
            MakeUnique<EngineApp>(pluginAlloc.Context(), EngineConfig{.headless = true, .workers = 0});
        CHECK_TRUE(static_cast<bool>(app), "MakeUnique<EngineApp>");
        CHECK_TRUE(app->Inject(services).IsOk(), "EngineApp::Inject");

        PluginFaultMode faultA = PluginFaultMode::None;
        PluginFaultMode faultB = PluginFaultMode::None;

        // Add plugins in scrambled order to also verify topological dependency sorting.
        const StringView depCounter[1] = {"EventCounter"};
        const StringView depA[2] = {"EventCounter", "PluginA"};

        Unique<IPlugin> counterOwn = OwnTracked<headless::EventCounterPlugin>(pluginAlloc, pulseEvent);
        auto* counterPtr = static_cast<headless::EventCounterPlugin*>(counterOwn.Get());
        Unique<IPlugin> plugAOwn = OwnTracked<FaultablePlugin<ProbeServiceA>>(
            pluginAlloc, "PluginA", Span<const StringView>(depCounter, 1), pulseEvent, pluginAlloc, telemetry, &faultA,
            10u);
        auto* plugAPtr = static_cast<FaultablePlugin<ProbeServiceA>*>(plugAOwn.Get());
        Unique<IPlugin> plugBOwn = OwnTracked<FaultablePlugin<ProbeServiceB>>(
            pluginAlloc, "PluginB", Span<const StringView>(depA, 2), pulseEvent, pluginAlloc, telemetry, &faultB, 20u);

        CHECK_TRUE(app->AddPlugin(std::move(plugBOwn)).IsOk(), "AddPlugin B");
        CHECK_TRUE(app->AddPlugin(std::move(plugAOwn)).IsOk(), "AddPlugin A");
        CHECK_TRUE(app->AddPlugin(std::move(counterOwn)).IsOk(), "AddPlugin EventCounter");

        // Phase 1: Inject mid-build failure or startup cancel depending on cycle parity.
        telemetry.ResetLog();
        if ((cycle % 3u) == 0u) {
            faultA = PluginFaultMode::FailAfterRegister;
            Result<void> failInit = app->Initialize();
            CHECK_TRUE(!failInit && failInit.Code() == ErrorCode::InternalError, "Expected mid-build failure on PluginA");
            CHECK_TRUE(!app->Published() && app->Stopped(), "App must return to Idle after PluginA failure");
            CHECK_TRUE(app->Services() == 0 && app->Effects() == 0, "Zero services/effects after PluginA rollback");
            CHECK_TRUE(telemetry.livePayloadBuffers == 0, "PluginA payload freed on mid-build rollback");
            CHECK_TRUE(counterPtr->shutdowns == 1, "Earlier EventCounter received Shutdown during unwind");
            CHECK_TRUE(plugAPtr->shutdownCount == 0, "Failing PluginA scope disposed without Shutdown");
            ++stats.midBuildFailuresRecovered;
        } else if ((cycle % 3u) == 1u) {
            faultB = PluginFaultMode::FailAfterRegister;
            Result<void> failInit = app->Initialize();
            CHECK_TRUE(!failInit && failInit.Code() == ErrorCode::InternalError, "Expected mid-build failure on PluginB");
            CHECK_TRUE(!app->Published() && app->Stopped(), "App must return to Idle after PluginB failure");
            CHECK_TRUE(app->Services() == 0 && app->Effects() == 0, "Zero services/effects after PluginB rollback");
            CHECK_TRUE(telemetry.livePayloadBuffers == 0, "Both PluginA and PluginB payloads freed");
            // LIFO unwind check: PluginB (tag 20) disposed BEFORE PluginA (tag 10)!
            CHECK_TRUE(telemetry.disposeCount == 2 && telemetry.disposeLog[0] == 20u && telemetry.disposeLog[1] == 10u,
                       "EffectScope LIFO reverse unwind order violated");
            ++stats.midBuildFailuresRecovered;
        } else {
            faultB = PluginFaultMode::CancelStartup;
            Result<void> cancelInit = app->Initialize();
            CHECK_TRUE(!cancelInit && cancelInit.Code() == ErrorCode::Canceled, "Expected startup Canceled on PluginB");
            CHECK_TRUE(!app->Published() && app->Stopped(), "App Idle after CancelStartup");
            CHECK_TRUE(app->Services() == 0 && app->Effects() == 0, "Zero residue after CancelStartup");
            CHECK_TRUE(telemetry.livePayloadBuffers == 0, "All payloads freed after CancelStartup");
            CHECK_TRUE(telemetry.disposeCount == 2 && telemetry.disposeLog[0] == 20u && telemetry.disposeLog[1] == 10u,
                       "CancelStartup unwind order violated");
            ++stats.cancelUnwindsRecovered;
        }

        // Phase 2: Clear fault and retry Initialize() on the SAME EngineApp!
        faultA = PluginFaultMode::None;
        faultB = PluginFaultMode::None;
        const unsigned shutdownsBeforeRun = counterPtr->shutdowns;
        telemetry.ResetLog();
        Result<void> okInit = app->Initialize();
        CHECK_TRUE(okInit.IsOk() && app->Published(), "Retry Initialize after rollback must succeed");
        CHECK_TRUE(app->Services() == 3, "All 3 services registered after retry");
        CHECK_TRUE(telemetry.livePayloadBuffers == 2, "Both plugin payloads live");

        // Runtime lock verification: Find must return nullptr while Published.
        CHECK_TRUE(app->Registry().Find<headless::EventCounterPlugin>() == nullptr,
                   "ServiceRegistry must lock dynamic lookup at runtime");

        // Execute live control event + fixed ticks.
        const uint32_t stageBefore = telemetry.stageCalls;
        const uint32_t evtBefore = telemetry.eventCalls;
        const unsigned counterBefore = counterPtr->events;
        app->Emit(pulseEvent);
        CHECK_TRUE(app->StepFixedTicks(2).IsOk(), "StepFixedTicks(2) after retry");
        CHECK_TRUE(counterPtr->events == counterBefore + 1, "EventCounterPlugin received control event");
        CHECK_TRUE(telemetry.eventCalls == evtBefore + 2, "Both FaultablePlugins received control event");
        CHECK_TRUE(telemetry.stageCalls == stageBefore + 4, "Both stage systems ran twice");

        // Phase 3: Pending-callback unload guard!
        const uint64_t liveToken = app->Token();
        CHECK_TRUE(app->TryEnter(liveToken), "TryEnter #1");
        CHECK_TRUE(app->TryEnter(liveToken), "TryEnter #2");
        CHECK_TRUE(app->TryEnter(liveToken), "TryEnter #3");

        // Shutdown while 3 callbacks are in-flight MUST NOT unload plugins.
        app->Shutdown();
        CHECK_TRUE(!app->Stopped(), "Shutdown must defer unload while callbacks are active");
        CHECK_TRUE(counterPtr->shutdowns == shutdownsBeforeRun, "EventCounterPlugin must not unload while borrowed");
        CHECK_TRUE(!app->TryEnter(liveToken), "Closed gate must reject new TryEnter during Draining");

        app->Leave();
        app->Shutdown();
        CHECK_TRUE(!app->Stopped(), "Still draining with 2 callbacks left");
        app->Leave();
        app->Shutdown();
        CHECK_TRUE(!app->Stopped(), "Still draining with 1 callback left");

        // Final Leave + Shutdown retry must complete clean LIFO unload!
        app->Leave();
        app->Shutdown();
        CHECK_TRUE(app->Stopped(), "Shutdown must complete once final callback leaves");
        CHECK_TRUE(counterPtr->shutdowns == shutdownsBeforeRun + 1, "EventCounterPlugin Shutdown called once");
        CHECK_TRUE(app->Services() == 0 && app->Effects() == 0, "Zero services/effects after clean Shutdown");
        CHECK_TRUE(telemetry.livePayloadBuffers == 0, "Zero live payload buffers after Shutdown");
        CHECK_TRUE(telemetry.disposeCount == 2 && telemetry.disposeLog[0] == 20u && telemetry.disposeLog[1] == 10u,
                   "Clean Shutdown LIFO unwind order violated");

        // Duplicate Shutdown must be idempotent (no double unload / double free).
        app->Shutdown();
        CHECK_TRUE(counterPtr->shutdowns == shutdownsBeforeRun + 1, "Duplicate Shutdown must not double-unload");

        ++stats.unloadGuardsVerified;
        ++stats.lifecycleCycles;
    }

    CHECK_TRUE(telemetry.livePluginInstances == 0, "Zero live plugin instances after cycles");
    CHECK_TRUE(telemetry.livePayloadBuffers == 0, "Zero live payload buffers after cycles");

    // 2B. ModuleGraph fault injection: missing dependency, 2-cycle, duplicate plugin.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices services = host.Services();
        services.memory = &pluginAlloc;

        // Missing dependency
        {
            Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), EngineConfig{.headless = true});
            CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Inject missing-dep app");
            CHECK_TRUE(app->AddPlugin(OwnTracked<GraphDummyPlugin>(pluginAlloc, "Lonely", "DoesNotExist")).IsOk(),
                       "Add Lonely");
            Result<void> r = app->Initialize();
            CHECK_TRUE(!r && r.Code() == ErrorCode::MissingDependency, "Missing dependency must fail Initialize");
            ++stats.graphFaultsRejected;
        }
        // Cyclic dependency
        {
            Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), EngineConfig{.headless = true});
            CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Inject cycle app");
            CHECK_TRUE(app->AddPlugin(OwnTracked<GraphDummyPlugin>(pluginAlloc, "CycleA", "CycleB")).IsOk(),
                       "Add CycleA");
            CHECK_TRUE(app->AddPlugin(OwnTracked<GraphDummyPlugin>(pluginAlloc, "CycleB", "CycleA")).IsOk(),
                       "Add CycleB");
            Result<void> r = app->Initialize();
            CHECK_TRUE(!r && r.Code() == ErrorCode::CyclicDependency && app->Diagnostic().size >= 2,
                       "Cycle must fail Initialize with diagnostic chain");
            ++stats.graphFaultsRejected;
        }
        // Duplicate plugin
        {
            Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), EngineConfig{.headless = true});
            CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Inject dup app");
            CHECK_TRUE(app->AddPlugin(OwnTracked<GraphDummyPlugin>(pluginAlloc, "Dup", "")).IsOk(), "Add Dup #1");
            Result<void> r = app->AddPlugin(OwnTracked<GraphDummyPlugin>(pluginAlloc, "Dup", ""));
            CHECK_TRUE(!r && r.Code() == ErrorCode::AlreadyExists, "Duplicate plugin must be rejected");
            ++stats.graphFaultsRejected;
        }
    }

    // 2C. EffectScope capacity exhaustion preserves prior entries and unwinds LIFO.
    {
        EffectScope limited(4);
        uint32_t order[4]{};
        unsigned pos = 0;
        struct TagCtx {
            uint32_t* order;
            unsigned* pos;
            uint32_t tag;
        };
        TagCtx ctxs[5] = {
            {order, &pos, 1}, {order, &pos, 2}, {order, &pos, 3}, {order, &pos, 4}, {order, &pos, 5},
        };
        for (unsigned i = 0; i < 4; ++i) {
            Result<void> tr = limited.Track(Callback<void()>{
                [](void* c) {
                    TagCtx* t = static_cast<TagCtx*>(c);
                    t->order[(*t->pos)++] = t->tag;
                },
                &ctxs[i]});
            CHECK_TRUE(tr.IsOk(), "EffectScope::Track under limit");
        }
        Result<void> overflow = limited.Track(Callback<void()>{[](void*) {}, &ctxs[4]});
        CHECK_TRUE(!overflow && overflow.Code() == ErrorCode::OutOfCapacity, "EffectScope must reject 5th entry");
        CHECK_TRUE(limited.TrackedCount() == 4, "EffectScope preserved 4 entries on OutOfCapacity");
        limited.DisposeAll();
        CHECK_TRUE(pos == 4 && order[0] == 4 && order[1] == 3 && order[2] == 2 && order[3] == 1,
                   "EffectScope disposed 4 entries in exact reverse order");
    }

    // 2D. Deterministic OOM fault injection via TrackedAllocator + MemoryAccounting diagnostics.
    {
        WorldManager mgr(worldAlloc.Context(), kSessionId, UINT64_C(0x100000001));
        const uint64_t failCountBefore = accounting.Global().failureCount;
        // Inject OOM on every allocation offset 0..3 during WorldManager::Create (SceneWorld + ComponentPool buffers).
        for (uint32_t failIdx = 0; failIdx < 4; ++failIdx) {
            const uint64_t activeBefore = worldAlloc.ActiveCount();
            worldAlloc.ArmFailAfter(failIdx);
            Result<WorldKey> oomCreate = mgr.Create();
            worldAlloc.DisarmFail();
            CHECK_TRUE(!oomCreate && oomCreate.Code() == ErrorCode::OutOfMemory,
                       "WorldManager::Create must return OutOfMemory on injected OOM");
            CHECK_TRUE(worldAlloc.ActiveCount() == activeBefore,
                       "Failed WorldManager::Create leaked partial allocations");
            ++stats.oomFaultsRecovered;
        }
        CHECK_TRUE(accounting.Global().failureCount >= failCountBefore + 4,
                   "MemoryAccounting did not record allocation failures");

        // Retry after clearing OOM must succeed cleanly!
        Result<WorldKey> okWorld = mgr.Create();
        CHECK_TRUE(okWorld.IsOk(), "WorldManager::Create retry after OOM must succeed");
        SceneWorld* w = mgr.Find(okWorld.Value());
        CHECK_TRUE(w->Spawn({10, 1}, {42, {}}).IsOk(), "Spawn after OOM recovery");

        // Inject OOM during ReadSnapshot -> old world remains intact, retry succeeds.
        worldAlloc.ArmFailAfter(0);
        Result<SnapshotReader> oomSnap = w->ReadSnapshot();
        worldAlloc.DisarmFail();
        CHECK_TRUE(!oomSnap && oomSnap.Code() == ErrorCode::OutOfMemory, "ReadSnapshot OOM");
        ++stats.oomFaultsRecovered;

        // 2E. Shared SnapshotReader refcount outliving WorldManager::Stop -> zero dangling refcounts!
        const uint64_t activeWithWorld = worldAlloc.ActiveCount();
        Result<SnapshotReader> snap1 = w->ReadSnapshot();
        CHECK_TRUE(snap1.IsOk() && snap1.Value().Rows().Size() == 1, "ReadSnapshot recovery");
        {
            SnapshotReader copyA = snap1.Value();
            SnapshotReader copyB = copyA;
            CHECK_TRUE(mgr.Stop(okWorld.Value()).IsOk(), "Stop world while SnapshotReaders live");
            // World pages freed, but SnapshotPage still alive via SharedCount!
            CHECK_TRUE(worldAlloc.ActiveCount() > 0 && worldAlloc.ActiveCount() < activeWithWorld,
                       "SnapshotPage must remain alive while readers hold references");
            CHECK_TRUE(copyB.Rows().Size() == 1 && copyB.Rows()[0].data.score == 42,
                       "SnapshotReader data readable after WorldManager::Stop");
        }
        // copyA & copyB dropped, snap1 still alive.
        CHECK_TRUE(worldAlloc.ActiveCount() > 0 && snap1.Value().Rows()[0].data.score == 42,
                   "SnapshotPage still alive while final reader lives");
        snap1 = Result<SnapshotReader>(Error{ErrorCode::NotFound, "Stress", "drop"});
        CHECK_TRUE(worldAlloc.ActiveCount() == 0 && worldAlloc.ActiveBytes() == 0,
                   "SnapshotPage must free cleanly to 0 active allocations when final reader drops");
        ++stats.refcountSnapshotsVerified;
    }

    // 2F. Repeated same-instance EngineApp Initialize -> Run -> Shutdown -> Re-Initialize churn.
    // Exercises monotonic token epochs, stale token rejection across generations, clean tick/clock/hitstop/
    // FrameTimingRing resets, interleaved mid-build failures & cancel unwinds, draining guards, and 0 leaks.
    {
        const uint64_t pluginActiveBefore = pluginAlloc.ActiveCount();
        pal::HeadlessHost host;
        pal::PlatformHostServices services = host.Services();
        services.memory = &pluginAlloc;

        EngineConfig cfg{};
        cfg.fixedDeltaSeconds = 0.01;
        cfg.maxFrameDelta = 0.25;
        cfg.maxSubSteps = 4;
        cfg.headless = true;
        cfg.workers = 0;

        Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), cfg);
        CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Create & Inject persistent EngineApp");

        PluginFaultMode faultA = PluginFaultMode::None;
        PluginFaultMode faultB = PluginFaultMode::None;
        const StringView depCounter[1] = {"EventCounter"};
        const StringView depA[2] = {"EventCounter", "PluginA"};

        Unique<IPlugin> counterOwn = OwnTracked<headless::EventCounterPlugin>(pluginAlloc, pulseEvent);
        auto* counterPtr = static_cast<headless::EventCounterPlugin*>(counterOwn.Get());
        Unique<IPlugin> plugAOwn = OwnTracked<FaultablePlugin<ProbeServiceA>>(
            pluginAlloc, "PluginA", Span<const StringView>(depCounter, 1), pulseEvent, pluginAlloc, telemetry, &faultA,
            10u);
        Unique<IPlugin> plugBOwn = OwnTracked<FaultablePlugin<ProbeServiceB>>(
            pluginAlloc, "PluginB", Span<const StringView>(depA, 2), pulseEvent, pluginAlloc, telemetry, &faultB, 20u);

        CHECK_TRUE(app->AddPlugin(std::move(plugBOwn)).IsOk(), "Reinit AddPlugin B");
        CHECK_TRUE(app->AddPlugin(std::move(plugAOwn)).IsOk(), "Reinit AddPlugin A");
        CHECK_TRUE(app->AddPlugin(std::move(counterOwn)).IsOk(), "Reinit AddPlugin EventCounter");

        uint64_t prevToken = app->Token();
        constexpr unsigned kReinitGenerations = 64u;
        for (unsigned gen = 0; gen < kReinitGenerations; ++gen) {
            if ((gen % 4u) == 1u) {
                telemetry.ResetLog();
                faultA = PluginFaultMode::FailAfterRegister;
                Result<void> f = app->Initialize();
                CHECK_TRUE(!f && f.Code() == ErrorCode::InternalError && app->Stopped() && !app->Published(),
                           "Reinit mid-build faultA leaves same app Idle");
                CHECK_TRUE(app->Services() == 0 && app->Effects() == 0 && telemetry.livePayloadBuffers == 0,
                           "Reinit faultA zero residue");
                faultA = PluginFaultMode::None;
                ++stats.midBuildFailuresRecovered;
            } else if ((gen % 4u) == 3u) {
                telemetry.ResetLog();
                faultB = PluginFaultMode::CancelStartup;
                Result<void> f = app->Initialize();
                CHECK_TRUE(!f && f.Code() == ErrorCode::Canceled && app->Stopped() && !app->Published(),
                           "Reinit CancelStartup leaves same app Idle");
                CHECK_TRUE(telemetry.disposeCount == 2 && telemetry.disposeLog[0] == 20u &&
                               telemetry.disposeLog[1] == 10u && telemetry.livePayloadBuffers == 0,
                           "Reinit CancelStartup LIFO unwind");
                faultB = PluginFaultMode::None;
                ++stats.cancelUnwindsRecovered;
            }

            telemetry.ResetLog();
            const unsigned shutdownsBefore = counterPtr->shutdowns;
            Result<void> initRes = app->Initialize();
            CHECK_TRUE(initRes.IsOk() && app->Published() && !app->Stopped(), "Same-app re-Initialize succeeded");
            const uint64_t genToken = app->Token();
            CHECK_TRUE(genToken > prevToken, "EngineApp::Token must strictly increase across reinit generations");
            if (prevToken != 0u) {
                CHECK_TRUE(!app->TryEnter(prevToken), "Stale token from previous generation must be rejected");
            }
            CHECK_TRUE(app->CurrentTick() == 0u && app->CommittedTick() == 0u && app->PendingBacklogTicks() == 0u,
                       "Tick and backlog counters reset to 0 on re-Initialize");
            CHECK_TRUE(app->Services() == 3u && telemetry.livePayloadBuffers == 2 &&
                           app->Registry().Find<headless::EventCounterPlugin>() == nullptr,
                       "Services published and locked on re-Initialize");
            CHECK_TRUE(fabs(app->TimeScale() - 1.0) <= 1e-12 && !app->IsHitstopActive() &&
                           app->FrameTiming() != nullptr && app->FrameTiming()->Count() == 0u,
                       "TimeScale, hitstop, and FrameTimingRing reset cleanly on re-Initialize");

            Result<void> dupInit = app->Initialize();
            CHECK_TRUE(!dupInit && dupInit.Code() == ErrorCode::InvalidState && app->Published() &&
                           app->Token() == genToken,
                       "Duplicate Initialize while Live rejected fail-closed");

            const uint32_t ticksToRun = 1u + (gen % 4u);
            const unsigned evBefore = counterPtr->events;
            const uint32_t stageBefore = telemetry.stageCalls;
            app->Emit(pulseEvent);
            CHECK_TRUE(app->StepFixedTicks(ticksToRun).IsOk(), "Reinit StepFixedTicks");
            CHECK_TRUE(app->CurrentTick() == ticksToRun && app->CommittedTick() == ticksToRun,
                       "Reinit tick counters match steps");
            CHECK_TRUE(counterPtr->events == evBefore + 1u && telemetry.stageCalls == stageBefore + ticksToRun * 2u,
                       "Reinit events & stage systems fired");
            CHECK_TRUE(app->SetTimeScale(0.5 + 0.25 * static_cast<double>(gen % 4u)).IsOk(),
                       "Reinit SetTimeScale before shutdown");
            CHECK_TRUE(app->TriggerHitstop(0.05, HitstopPolicy::Replace).IsOk() && app->IsHitstopActive(),
                       "Reinit TriggerHitstop before shutdown");
            CHECK_TRUE(app->Tick(0.01).IsOk() && app->LastFrameReport().wasHitstop &&
                           app->FrameTiming()->Count() >= 2u,
                       "Reinit hitstop frame recorded in FrameTimingRing");

            if ((gen & 1u) == 0u) {
                CHECK_TRUE(app->TryEnter(genToken) && app->TryEnter(genToken), "Reinit draining TryEnter x2");
                app->Shutdown();
                CHECK_TRUE(!app->Stopped() && !app->Published() && !app->TryEnter(genToken),
                           "Reinit draining defers unload and closes gate");
                CHECK_TRUE(counterPtr->shutdowns == shutdownsBefore, "Reinit plugin not unloaded while draining");
                app->Leave();
                app->Shutdown();
                CHECK_TRUE(!app->Stopped(), "Reinit still draining with 1 borrower");
                app->Leave();
                app->Shutdown();
                ++stats.unloadGuardsVerified;
            } else {
                app->Shutdown();
            }

            CHECK_TRUE(app->Stopped() && !app->Published(), "Reinit Shutdown reached Idle");
            CHECK_TRUE(counterPtr->shutdowns == shutdownsBefore + 1u && app->Services() == 0u && app->Effects() == 0u,
                       "Reinit Shutdown unwound all services and effects");
            CHECK_TRUE(telemetry.livePayloadBuffers == 0 && telemetry.disposeCount == 2u &&
                           telemetry.disposeLog[0] == 20u && telemetry.disposeLog[1] == 10u,
                       "Reinit Shutdown LIFO cleanup verified");
            CHECK_TRUE(app->CurrentTick() == ticksToRun && app->CommittedTick() == ticksToRun,
                       "Post-shutdown tick preserved for diagnostics before next re-Initialize");
            CHECK_TRUE(!app->StepFixedTicks(1).IsOk() && !app->Tick(0.01).IsOk(),
                       "StepFixedTicks/Tick rejected while Idle between reinit generations");

            prevToken = genToken;
            ++stats.reinitCycles;
        }

        app.Reset();
        CHECK_TRUE(telemetry.livePluginInstances == 0 && telemetry.livePayloadBuffers == 0,
                   "Zero live plugin instances/payloads after 64 same-app reinit cycles");
        CHECK_TRUE(pluginAlloc.ActiveCount() == pluginActiveBefore,
                   "Zero plugin allocator growth after 64 same-app reinit cycles");
    }

    return true;
}

// ============================================================================
// Suite 3: WP-02 Four Clock Domains + Fixed-Step Fail-Stop + WP-05 Input
// ============================================================================
static_assert(sizeof(input::ActionFrame) < 8192, "ActionFrame must stay WASM 64 KiB stack safe");

class FixedStepInputPlugin final : public IPlugin {
public:
    FixedStepInputPlugin(EngineApp* app, input::InputRouter* router, uint64_t* failAttempt, Stage* failStage)
        : m_app(app), m_router(router), m_failAttempt(failAttempt), m_failStage(failStage) {}

    StringView Name() const override {
        return "FixedStepInput";
    }

    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterStageSystem(Stage::First, "in_first", {OnFirst, this});
        if (r) {
            r = ctx.RegisterStageSystem(Stage::FixedUpdate, "in_fixed", {OnFixed, this});
        }
        if (r) {
            r = ctx.RegisterStageSystem(Stage::PostUpdate, "in_post", {OnPost, this});
        }
        if (r) {
            r = ctx.RegisterStageSystem(Stage::Update, "in_update", {OnUpdate, this});
        }
        if (r) {
            r = ctx.RegisterFixedStepCommit({OnCommit, this}, {OnRollback, this});
        }
        return r;
    }

    uint64_t committedHash = UINT64_C(14695981039346656037);
    uint64_t candidateHash = UINT64_C(14695981039346656037);
    unsigned committedSteps = 0;
    unsigned rollbacks = 0;
    FrameTimeView lastFrameTime{};

private:
    static uint64_t Mix(uint64_t h, uint64_t v) noexcept {
        h ^= v;
        return h * UINT64_C(1099511628211);
    }
    static void OnFirst(void* p, float) {
        FixedStepInputPlugin& self = *static_cast<FixedStepInputPlugin*>(p);
        Result<const input::ActionFrame*> began = self.m_router->BeginStep(self.m_app->CurrentTick());
        if (!began) {
            self.m_app->AbortFrame(began.GetError());
            return;
        }
        self.candidateHash = Mix(self.committedHash, self.m_app->CurrentTick());
    }
    static void OnFixed(void* p, float) {
        FixedStepInputPlugin& self = *static_cast<FixedStepInputPlugin*>(p);
        const input::ActionFrame* frame = self.m_router->CandidateFrame();
        if (!frame) {
            self.m_app->AbortFrame(Error{ErrorCode::InvalidState, "Stress", "missing candidate frame"});
            return;
        }
        const input::ActionSnapshot* jump = frame->Find(1u);
        const input::ActionSnapshot* move = frame->Find(2u);
        uint64_t bits = static_cast<uint64_t>(frame->Modifiers());
        if (jump && jump->held) {
            bits |= 0x100u;
        }
        if (jump && jump->justPressed) {
            bits |= 0x200u;
        }
        if (move && move->held) {
            bits |= 0x400u;
        }
        self.candidateHash = Mix(self.candidateHash, bits);
        self.candidateHash = Mix(self.candidateHash, static_cast<uint32_t>(frame->WheelYQuantized()));
        if (self.m_failAttempt && *self.m_failAttempt == self.m_app->CurrentTick() &&
            self.m_failStage && *self.m_failStage == Stage::FixedUpdate) {
            self.m_app->AbortFrame(Error{ErrorCode::IOError, "Stress", "fixed fail"});
        }
    }
    static void OnPost(void* p, float) {
        FixedStepInputPlugin& self = *static_cast<FixedStepInputPlugin*>(p);
        if (self.m_failAttempt && *self.m_failAttempt == self.m_app->CurrentTick() &&
            self.m_failStage && *self.m_failStage == Stage::PostUpdate) {
            self.m_app->AbortFrame(Error{ErrorCode::IOError, "Stress", "post fail"});
        }
    }
    static void OnCommit(void* p, uint64_t tick) {
        FixedStepInputPlugin& self = *static_cast<FixedStepInputPlugin*>(p);
        (void)self.m_router->CommitStep(tick);
        self.committedHash = self.candidateHash;
        ++self.committedSteps;
    }
    static void OnRollback(void* p, uint64_t committedTick, Stage, Error) {
        FixedStepInputPlugin& self = *static_cast<FixedStepInputPlugin*>(p);
        (void)self.m_router->RollbackStep(committedTick + 1u);
        self.candidateHash = self.committedHash;
        ++self.rollbacks;
    }
    static void OnUpdate(void* p, float) {
        FixedStepInputPlugin& self = *static_cast<FixedStepInputPlugin*>(p);
        self.lastFrameTime = self.m_app->CurrentFrameTime();
    }

    EngineApp* m_app = nullptr;
    input::InputRouter* m_router = nullptr;
    uint64_t* m_failAttempt = nullptr;
    Stage* m_failStage = nullptr;
};

bool RunFixedStepFailStopAndInputStress(TrackedAllocator& pluginAlloc, TrackedAllocator& inputAlloc,
                                        StressStats& stats) {
    // Prepare reusable ActionMap using WP-05 W3C PhysicalKey codes.
    input::ActionMap actionMap;
    const input::ActionDef defs[2] = {
        {1u, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 2u, input::kGlobalContextGroup},
        {2u, input::ActionValueType::Button, input::AggregateMode::MaxMagnitude, 0u, input::kGlobalContextGroup},
    };
    const input::InputBinding binds[2] = {
        {101u, 1u, input::DeviceKind::Keyboard, input::ControlCode(input::PhysicalKey::Space)},
        {102u, 2u, input::DeviceKind::Keyboard, input::ControlCode(input::PhysicalKey::KeyW)},
    };
    CHECK_TRUE(actionMap.Load(inputAlloc.Context(), {defs, 2}, {binds, 2}).IsOk(), "ActionMap::Load");

    auto runScenario = [&](uint64_t failAt, Stage failStage, uint64_t& outHash) -> bool {
        pal::HeadlessHost host;
        pal::PlatformHostServices services = host.Services();
        services.memory = &pluginAlloc;

        input::InputRouter router;
        const input::InputScope scope{kSessionId, UINT64_C(0x100000001), 0u};
        CHECK_TRUE(router.Initialize(inputAlloc.Context(), scope, actionMap).IsOk(), "InputRouter::Initialize");
        Result<input::DeviceId> kb = router.Connect(input::DeviceKind::Keyboard, 1000u);
        Result<input::DeviceId> mouse = router.Connect(input::DeviceKind::Mouse, 1000u);
        CHECK_TRUE(kb.IsOk() && mouse.IsOk(), "Connect keyboard & mouse");

        // Stage deterministic W3C key + wheel events before stepping.
        CHECK_TRUE(router.CollectForTick({kb.Value(), input::EventKind::Down,
                                          input::ControlCode(input::PhysicalKey::Space), {1.0f, 0.0f}, 0u, false,
                                          input::kModShift},
                                         2000u, 1u)
                       .IsOk(),
                   "Collect Space down tick 1");
        CHECK_TRUE(router.CollectForTick({mouse.Value(), input::EventKind::Wheel,
                                          input::ControlCode(input::PhysicalKey::MouseWheel), {0.0f, 1.5f}, 0u, false,
                                          input::kModNone},
                                         3000u, 2u)
                       .IsOk(),
                   "Collect Wheel tick 2");
        CHECK_TRUE(router.CollectForTick({kb.Value(), input::EventKind::Down,
                                          input::ControlCode(input::PhysicalKey::KeyW), {1.0f, 0.0f}, 0u, false,
                                          input::kModNone},
                                         4000u, 3u)
                       .IsOk(),
                   "Collect KeyW down tick 3");

        EngineConfig cfg{};
        cfg.fixedDeltaSeconds = 0.01;
        cfg.maxFrameDelta = 0.25;
        cfg.maxSubSteps = 4;
        cfg.headless = true;
        Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), cfg);
        CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Create & Inject EngineApp");

        uint64_t activeFail = failAt;
        Stage activeStage = failStage;
        Unique<IPlugin> plugOwn =
            OwnTracked<FixedStepInputPlugin>(pluginAlloc, app.Get(), &router, &activeFail, &activeStage);
        auto* plug = static_cast<FixedStepInputPlugin*>(plugOwn.Get());
        CHECK_TRUE(static_cast<bool>(plugOwn) && app->AddPlugin(std::move(plugOwn)).IsOk() && app->Initialize().IsOk(),
                   "Initialize FixedStepInputPlugin");

        if (failAt == 0u) {
            CHECK_TRUE(app->Tick(0.03).IsOk(), "Fault-free Tick(0.03)");
            CHECK_TRUE(app->CurrentTick() == 3u && app->CommittedTick() == 3u && router.Tick() == 3u,
                       "Fault-free tick & router synced to 3");
        } else {
            Result<void> failed = app->Tick(0.03);
            CHECK_TRUE(!failed && failed.Code() == ErrorCode::IOError, "Expected injected IOError fail-stop");
            CHECK_TRUE(app->CurrentTick() == failAt - 1u && app->CommittedTick() == failAt - 1u &&
                           router.Tick() == failAt - 1u,
                       "Kernel & InputRouter rolled back to exact committed prefix");
            CHECK_TRUE(plug->rollbacks == 1u && app->LastFrameReport().hasError &&
                           app->LastFrameReport().failedStage == failStage &&
                           app->LastFrameReport().failedAttemptTick == failAt &&
                           app->LastFrameReport().substepDroppedTicks == 0u,
                       "FrameReport fail-stop invariants");

            activeFail = 0u;
            CHECK_TRUE(app->Tick(0.0).IsOk(), "Tick(0.0) backlog recovery after fail-stop");
            CHECK_TRUE(app->CurrentTick() == 3u && app->CommittedTick() == 3u && router.Tick() == 3u &&
                           app->PendingBacklogTicks() == 0u,
                       "Recovered exact 3 ticks & zero backlog");
            ++stats.failStopRecovered;
        }
        outHash = plug->committedHash;

        // Verify four clock domains + pause uiUnscaledDt > 0 + OnHostSuspend Alt-Tab recovery on fault-free run.
        if (failAt == 0u) {
            CHECK_TRUE(app->Tick(0.005).IsOk(), "Half-step Tick(0.005)");
            CHECK_TRUE(fabsf(app->InterpolationAlpha() - 0.5f) <= 1e-4f &&
                           fabsf(plug->lastFrameTime.visualDt - 0.005f) <= 1e-5f &&
                           fabsf(plug->lastFrameTime.uiUnscaledDt - 0.005f) <= 1e-5f,
                       "Four clock domains half-step alpha");
            host.NotifyPause(true);
            CHECK_TRUE(app->Tick(0.02).IsOk(), "Paused Tick(0.02)");
            CHECK_TRUE(app->CurrentTick() == 3u && fabsf(app->InterpolationAlpha()) <= 1e-5f &&
                           fabsf(plug->lastFrameTime.visualDt) <= 1e-5f &&
                           fabsf(plug->lastFrameTime.uiUnscaledDt - 0.02f) <= 1e-5f,
                       "Paused clock keeps uiUnscaledDt > 0 while freezing visualDt");
            ++stats.clockChecksVerified;

            // Alt-Tab / Host suspend releases physical bits so next key press after resume is never swallowed.
            CHECK_TRUE(router.OnHostSuspend(5000u, false).IsOk(), "OnHostSuspend");
            host.NotifyPause(false);
            CHECK_TRUE(app->Tick(0.01).IsOk(), "First realtime frame after resume suppressed");
            CHECK_TRUE(router.CollectForTick({kb.Value(), input::EventKind::Down,
                                              input::ControlCode(input::PhysicalKey::Space), {1.0f, 0.0f}, 0u, false,
                                              input::kModNone},
                                             6000u, 4u)
                           .IsOk(),
                       "Collect fresh Space down after suspend");
            CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 4u && router.Tick() == 4u,
                       "Step tick 4 after suspend");
            const input::ActionFrame* pub = router.PublishedFrame();
            CHECK_TRUE(pub != nullptr && pub->Find(1u) != nullptr && pub->Find(1u)->justPressed,
                       "First key press after OnHostSuspend must produce justPressed");
            ++stats.inputChecksVerified;
        }

        app->Shutdown();
        router.Shutdown();
        return true;
    };

    uint64_t refHash = 0;
    CHECK_TRUE(runScenario(0u, Stage::FixedUpdate, refHash), "Fault-free reference scenario");
    const Stage stages[2] = {Stage::FixedUpdate, Stage::PostUpdate};
    for (Stage st : stages) {
        for (uint64_t failAt = 1u; failAt <= 3u; ++failAt) {
            uint64_t recHash = 0;
            CHECK_TRUE(runScenario(failAt, st, recHash), "Fail-stop recovery scenario");
            CHECK_TRUE(recHash == refHash, "Recovered fixed-step + input hash must match fault-free reference");
        }
    }
    actionMap.Clear();
    return true;
}

class SealAndShutdownPlugin final : public IPlugin {
public:
    SealAndShutdownPlugin(EngineApp* app, uint64_t* sealFailTick, uint64_t* shutdownAtCommitTick)
        : m_app(app), m_sealFailTick(sealFailTick), m_shutdownAtCommitTick(shutdownAtCommitTick) {}

    StringView Name() const override {
        return "SealAndShutdown";
    }

    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterStageSystem(Stage::FixedUpdate, "seal_fixed", {OnFixed, this});
        if (r) {
            r = ctx.RegisterStageSystem(Stage::Update, "seal_update", {OnUpdate, this});
        }
        if (r) {
            r = ctx.RegisterFixedStepCommit({OnCommit, this}, {OnRollback, this}, {OnSeal, this});
        }
        return r;
    }

    uint64_t committedHash = UINT64_C(14695981039346656037);
    uint64_t candidateHash = UINT64_C(14695981039346656037);
    uint32_t commits = 0;
    uint32_t rollbacks = 0;
    uint32_t sealCalls = 0;
    uint64_t lastRollbackTick = 0;
    ErrorCode lastRollbackCode = ErrorCode::Ok;
    FrameTimeView lastFrameTime{};

private:
    static uint64_t Mix(uint64_t h, uint64_t v) noexcept {
        h ^= v;
        return h * UINT64_C(1099511628211);
    }
    static void OnFixed(void* p, float) {
        auto& self = *static_cast<SealAndShutdownPlugin*>(p);
        self.candidateHash = Mix(self.committedHash, self.m_app->CurrentTick() * UINT64_C(0x9E3779B97F4A7C15));
    }
    static Result<void> OnSeal(void* p, uint64_t attemptTick) {
        auto& self = *static_cast<SealAndShutdownPlugin*>(p);
        ++self.sealCalls;
        if (!self.m_app->InCommitBoundary()) {
            return Error{ErrorCode::InvalidState, "Stress", "onSeal outside commit boundary"};
        }
        if (self.m_sealFailTick && *self.m_sealFailTick == attemptTick) {
            return Error{ErrorCode::VersionMismatch, "Stress", "injected seal refusal"};
        }
        return {};
    }
    static void OnCommit(void* p, uint64_t tick) {
        auto& self = *static_cast<SealAndShutdownPlugin*>(p);
        self.committedHash = self.candidateHash;
        ++self.commits;
        if (self.m_shutdownAtCommitTick && *self.m_shutdownAtCommitTick == tick) {
            self.m_app->Shutdown();
        }
    }
    static void OnRollback(void* p, uint64_t committedTick, Stage, Error err) {
        auto& self = *static_cast<SealAndShutdownPlugin*>(p);
        self.candidateHash = self.committedHash;
        self.lastRollbackTick = committedTick;
        self.lastRollbackCode = err.code;
        ++self.rollbacks;
    }
    static void OnUpdate(void* p, float) {
        auto& self = *static_cast<SealAndShutdownPlugin*>(p);
        self.lastFrameTime = self.m_app->CurrentFrameTime();
    }

    EngineApp* m_app = nullptr;
    uint64_t* m_sealFailTick = nullptr;
    uint64_t* m_shutdownAtCommitTick = nullptr;
};

bool RunSealHitstopAndCheckpointStress(TrackedAllocator& pluginAlloc, TrackedAllocator& worldAlloc,
                                       StressStats& stats) {
    // 3B. onSeal rejection + retry, deferred Shutdown inside onCommit, TimeScale/Hitstop policies & FrameTimingRing.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices services = host.Services();
        services.memory = &pluginAlloc;

        EngineConfig cfg{};
        cfg.fixedDeltaSeconds = 0.01;
        cfg.maxFrameDelta = 0.25;
        cfg.maxSubSteps = 4;
        cfg.headless = true;

        auto runRef = [&](uint64_t& outHash) -> bool {
            Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), cfg);
            CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Seal ref app");
            uint64_t noFail = 0;
            uint64_t noShut = 0;
            Unique<IPlugin> p = OwnTracked<SealAndShutdownPlugin>(pluginAlloc, app.Get(), &noFail, &noShut);
            auto* plug = static_cast<SealAndShutdownPlugin*>(p.Get());
            CHECK_TRUE(app->AddPlugin(std::move(p)).IsOk() && app->Initialize().IsOk(), "Seal ref init");
            CHECK_TRUE(app->Tick(0.03).IsOk() && app->CommittedTick() == 3u && plug->commits == 3u,
                       "Seal ref 3 ticks");
            outHash = plug->committedHash;
            app->Shutdown();
            return true;
        };

        uint64_t refHash = 0;
        CHECK_TRUE(runRef(refHash), "Seal reference run");

        for (uint64_t failTick = 1u; failTick <= 3u; ++failTick) {
            Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), cfg);
            CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "Seal fail app");
            uint64_t sealFail = failTick;
            uint64_t shutAt = 3u;
            Unique<IPlugin> p = OwnTracked<SealAndShutdownPlugin>(pluginAlloc, app.Get(), &sealFail, &shutAt);
            auto* plug = static_cast<SealAndShutdownPlugin*>(p.Get());
            CHECK_TRUE(app->AddPlugin(std::move(p)).IsOk() && app->Initialize().IsOk(), "Seal fail init");

            Result<void> failed = app->Tick(0.03);
            CHECK_TRUE(!failed && failed.Code() == ErrorCode::VersionMismatch, "onSeal refusal returned VersionMismatch");
            CHECK_TRUE(app->LastFrameReport().sealRejected && app->LastFrameReport().failedAttemptTick == failTick,
                       "FrameReport marked sealRejected");
            CHECK_TRUE(app->CurrentTick() == failTick - 1u && app->CommittedTick() == failTick - 1u,
                       "onSeal refusal kept committed prefix unchanged");
            CHECK_TRUE(plug->rollbacks == 1u && plug->lastRollbackTick == failTick - 1u &&
                           plug->lastRollbackCode == ErrorCode::VersionMismatch,
                       "onRollback invoked cleanly after onSeal refusal");
            ++stats.sealRollbacksVerified;

            sealFail = 0u;
            Result<void> rec = app->Tick(0.0);
            CHECK_TRUE(!rec && rec.Code() == ErrorCode::Canceled,
                       "Deferred Shutdown inside onCommit returns Canceled after committing tick 3");
            CHECK_TRUE(app->CommittedTick() == 3u && plug->commits == 3u && plug->committedHash == refHash,
                       "Deferred Shutdown preserved tick 3 commit and exact hash");
            CHECK_TRUE(!app->Published(), "App no longer Published after deferred Shutdown");
            app->Shutdown();
            CHECK_TRUE(app->Stopped(), "Final Shutdown completes cleanly after deferred Shutdown");
            ++stats.deferredShutdownsVerified;
        }

        Unique<EngineApp> app = MakeUnique<EngineApp>(pluginAlloc.Context(), cfg);
        CHECK_TRUE(static_cast<bool>(app) && app->Inject(services).IsOk(), "TimeScale app");
        uint64_t noFail = 0;
        uint64_t noShut = 0;
        Unique<IPlugin> p = OwnTracked<SealAndShutdownPlugin>(pluginAlloc, app.Get(), &noFail, &noShut);
        auto* plug = static_cast<SealAndShutdownPlugin*>(p.Get());
        CHECK_TRUE(app->AddPlugin(std::move(p)).IsOk() && app->Initialize().IsOk(), "TimeScale init");

        const double kNan = static_cast<double>(NAN);
        const double kInf = static_cast<double>(INFINITY);
        CHECK_TRUE(!app->SetTimeScale(kNan).IsOk() && !app->SetTimeScale(kInf).IsOk() &&
                       !app->SetTimeScale(-0.1).IsOk() && !app->SetTimeScale(4.1).IsOk() &&
                       fabs(app->TimeScale() - 1.0) <= 1e-12,
                   "SetTimeScale rejects NaN/Inf/out-of-range fail-closed");
        CHECK_TRUE(!app->SetMaxHitstopSeconds(0.0).IsOk() && !app->SetMaxHitstopSeconds(kNan).IsOk() &&
                       !app->SetMaxHitstopSeconds(61.0).IsOk(),
                   "SetMaxHitstopSeconds rejects non-positive/NaN/>60 fail-closed");
        CHECK_TRUE(!app->TriggerHitstop(kNan).IsOk() && !app->TriggerHitstop(kInf).IsOk() &&
                       !app->TriggerHitstop(-0.01).IsOk() &&
                       !app->TriggerHitstop(0.01, static_cast<HitstopPolicy>(99)).IsOk() && !app->IsHitstopActive(),
                   "TriggerHitstop rejects NaN/Inf/negative/invalid-policy fail-closed");
        CHECK_TRUE(!app->Tick(kNan).IsOk() && !app->Tick(kInf).IsOk(), "EngineApp::Tick rejects NaN/Inf delta");

        CHECK_TRUE(app->SetMaxHitstopSeconds(0.04).IsOk(), "SetMaxHitstopSeconds(0.04)");
        CHECK_TRUE(app->TriggerHitstop(0.02, HitstopPolicy::ExtendMax).IsOk(), "Hitstop ExtendMax 0.02");
        CHECK_TRUE(app->TriggerHitstop(0.01, HitstopPolicy::ExtendMax).IsOk() &&
                       fabs(app->HitstopRemainingSeconds() - 0.02) <= 1e-6,
                   "ExtendMax keeps larger remaining");
        CHECK_TRUE(app->TriggerHitstop(0.03, HitstopPolicy::AccumulateClamped).IsOk() &&
                       fabs(app->HitstopRemainingSeconds() - 0.04) <= 1e-6,
                   "AccumulateClamped caps at maxHitstopSeconds");
        CHECK_TRUE(app->TriggerHitstop(0.02, HitstopPolicy::Replace).IsOk() &&
                       fabs(app->HitstopRemainingSeconds() - 0.02) <= 1e-6,
                   "Replace sets exact duration");

        CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 0u && app->LastFrameReport().wasHitstop &&
                       fabsf(plug->lastFrameTime.visualDt) <= 1e-6f &&
                       fabsf(plug->lastFrameTime.uiUnscaledDt - 0.01f) <= 1e-5f,
                   "During hitstop gameplay freezes while uiUnscaledDt flows");
        CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 0u && app->LastFrameReport().wasHitstop &&
                       !app->IsHitstopActive(),
                   "Expiring hitstop frame clears freeze without catch-up burst");
        CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 1u && !app->LastFrameReport().wasHitstop,
                   "Post-hitstop frame resumes normal stepping");

        CHECK_TRUE(app->SetTimeScale(0.5).IsOk(), "SetTimeScale(0.5)");
        CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 1u &&
                       fabsf(app->InterpolationAlpha() - 0.5f) <= 1e-4f,
                   "0.5x timeScale half-step");
        CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 2u, "0.5x timeScale completes step");
        CHECK_TRUE(app->SetTimeScale(2.0).IsOk(), "SetTimeScale(2.0)");
        CHECK_TRUE(app->Tick(0.01).IsOk() && app->CurrentTick() == 4u, "2.0x timeScale runs 2 steps");

        for (unsigned i = 0; i < 125u; ++i) {
            CHECK_TRUE(app->Tick(0.001).IsOk(), "FrameTimingRing wraparound tick");
        }
        const FrameTimingSummary summary = app->FrameTimingStats(FrameTimingMetric::Total);
        CHECK_TRUE(summary.sampleCount == FrameTimingRing::kCapacity && summary.p50Us <= summary.p95Us &&
                       summary.p95Us <= summary.p99Us && summary.p99Us <= summary.maxUs &&
                       app->FrameTiming()->TotalRecorded() >= 130u && app->FrameTiming()->HitstopFrameCount() == 0u,
                   "FrameTimingRing wraparound and percentile monotonicity");
        app->ResetFrameTiming();
        CHECK_TRUE(app->FrameTiming()->IsEmpty() && app->FrameTimingStats().sampleCount == 0u,
                   "ResetFrameTiming clears ring");
        ++stats.timescaleChecksVerified;

        app->Shutdown();
    }

    // 3C. SceneWorld CaptureStep / RestoreStep transactional rollback, single-use guard & WorldManager::Replace.
    {
        WorldManager mgr(worldAlloc.Context(), kSessionId, UINT64_C(0x100000001));
        Result<WorldKey> created = mgr.Create(64u);
        CHECK_TRUE(created.IsOk(), "Create world for CaptureStep/RestoreStep");
        const WorldKey wk = created.Value();
        SceneWorld* w = mgr.Find(wk);
        CHECK_TRUE(w != nullptr && w->Reserve2DComponents(64u).IsOk(), "Reserve2DComponents for checkpoint");

        Result<EntityHandle> root = w->Spawn({700, 1}, {10, {}}, Transform2D::Translation({3.0f, 4.0f}));
        Result<EntityHandle> child = w->Spawn({700, 2}, {25, {700, 1}}, Transform2D::Translation({1.0f, -2.0f}));
        CHECK_TRUE(root.IsOk() && child.IsOk() && w->SetParent(child.Value(), root.Value()).IsOk(),
                   "Spawn checkpoint hierarchy");
        MetaComponent meta{};
        meta.kind = 9u;
        meta.flags = 0x5u;
        Sprite2DComponent spr{};
        spr.textureAssetId = 777u;
        EntityPropsComponent props{};
        props.hp = 120;
        CHECK_TRUE(w->SetMeta(child.Value(), meta).IsOk() && w->SetSprite2D(child.Value(), spr).IsOk() &&
                       w->SetEntityProps(child.Value(), props).IsOk() && w->Refresh().IsOk() &&
                       w->CapturePrevTransforms().IsOk(),
                   "Populate 2D pools & refresh before CaptureStep");

        Result<scene::Bytes> beforeCanon = scene::Canonical(*w, worldAlloc.Context());
        CHECK_TRUE(beforeCanon.IsOk(), "Canonical before CaptureStep");

        Array<scene::StepEntityState> scratch(worldAlloc.Context());
        CHECK_TRUE(scratch.Reserve(64u), "Reserve step checkpoint scratch");
        scene::StepCheckpoint cp{};
        CHECK_TRUE(w->CaptureStep(cp, scratch).IsOk(), "SceneWorld::CaptureStep");
        const scene::StepCheckpoint aliasCopy = cp;

        CHECK_TRUE(w->Destroy({wk, child.Value()}).IsOk(), "Queue pending destroy");
        scene::StepCheckpoint rejectedCp{};
        CHECK_TRUE(!w->CaptureStep(rejectedCp, scratch).IsOk(), "CaptureStep rejects world with pending commands");

        CHECK_TRUE(w->Commit().IsOk(), "Commit destructive mutation");
        Result<EntityHandle> extra = w->Spawn({700, 99}, {999, {}}, Transform2D::Translation({50.0f, 60.0f}));
        CHECK_TRUE(extra.IsOk() && w->SetLocal(root.Value(), Transform2D::Translation({-99.0f, 88.0f})).IsOk(),
                   "Mutate post-checkpoint world");

        CHECK_TRUE(w->RestoreStep(cp, scratch).IsOk(), "SceneWorld::RestoreStep");
        Result<scene::Bytes> afterCanon = scene::Canonical(*w, worldAlloc.Context());
        CHECK_TRUE(afterCanon.IsOk(), "Canonical after RestoreStep");
        Result<Optional<scene::Difference>> diff =
            scene::Compare(beforeCanon.Value().AsSpan(), afterCanon.Value().AsSpan());
        CHECK_TRUE(diff.IsOk() && !diff.Value().HasValue(), "RestoreStep canonical state byte-identical");
        CHECK_TRUE(w->Entities().AliveCount() == 2u && w->Entities().IsAlive(child.Value()) &&
                       !w->Entities().IsAlive(extra.Value()),
                   "RestoreStep restored exact alive/dead entity set");
        CHECK_TRUE(w->GetMeta(child.Value()) != nullptr && w->GetMeta(child.Value())->kind == 9u &&
                       w->GetSprite2D(child.Value()) != nullptr && w->GetSprite2D(child.Value())->textureAssetId == 777u &&
                       w->GetEntityProps(child.Value()) != nullptr && w->GetEntityProps(child.Value())->hp == 120,
                   "RestoreStep restored 2D component pools");

        scene::StepCheckpoint aliasMut = aliasCopy;
        CHECK_TRUE(!w->RestoreStep(cp, scratch).IsOk() && !w->RestoreStep(aliasMut, scratch).IsOk(),
                   "RestoreStep single-use consumption blocks replay and alias copies");

        Result<WorldKey> nextKey = mgr.NextReplacementKey(wk);
        CHECK_TRUE(nextKey.IsOk() && nextKey.Value() != wk, "NextReplacementKey");
        Unique<SceneWorld> badCand = MakeUnique<SceneWorld>(worldAlloc.Context(), wk, worldAlloc.Context(), 64u);
        CHECK_TRUE(static_cast<bool>(badCand) && badCand->Initialize().IsOk(), "Init mismatched replacement");
        CHECK_TRUE(!mgr.Replace(wk, badCand).IsOk() && mgr.Find(wk) == w,
                   "Replace rejects wrong candidate WorldKey without dropping current world");
        badCand.Reset();

        Unique<SceneWorld> goodCand =
            MakeUnique<SceneWorld>(worldAlloc.Context(), nextKey.Value(), worldAlloc.Context(), 64u);
        CHECK_TRUE(static_cast<bool>(goodCand) && goodCand->Initialize().IsOk() &&
                       goodCand->Spawn({701, 1}, {55, {}}).IsOk(),
                   "Init valid replacement candidate");
        Result<WorldKey> replaced = mgr.Replace(wk, goodCand);
        CHECK_TRUE(replaced.IsOk() && replaced.Value() == nextKey.Value() && mgr.Find(wk) == nullptr &&
                       mgr.Find(replaced.Value()) != nullptr && mgr.Find(replaced.Value())->Entities().AliveCount() == 1u,
                   "WorldManager::Replace atomically swaps world and invalidates old key");
        CHECK_TRUE(mgr.Stop(replaced.Value()).IsOk(), "Stop replaced world");
        ++stats.stepCheckpointsVerified;
    }

    return true;
}

} // namespace
} // namespace nova::runtime_stress

int main() {
    using namespace nova;
    using namespace nova::runtime_stress;

    MemoryAccounting accounting;
    const MemoryDomainId rootDomain = accounting.CreateDomain("RuntimeStressRoot");
    const MemoryDomainId worldDomain = accounting.CreateDomain("SceneWorlds", rootDomain);
    const MemoryDomainId pluginDomain = accounting.CreateDomain("KernelPlugins", rootDomain);
    const MemoryDomainId inputDomain = accounting.CreateDomain("InputRouters", rootDomain);
    if (rootDomain == kInvalidMemoryDomain || worldDomain == kInvalidMemoryDomain ||
        pluginDomain == kInvalidMemoryDomain || inputDomain == kInvalidMemoryDomain) {
        fprintf(stderr, "FAIL: CreateDomain failed\n");
        return 1;
    }

    TrackedAllocator worldAlloc(accounting, worldDomain);
    TrackedAllocator pluginAlloc(accounting, pluginDomain);
    TrackedAllocator inputAlloc(accounting, inputDomain);
    StressStats stats;

    if (!RunQueueSaturationStress(worldAlloc, stats)) {
        return 1;
    }
    if (!RunPluginLifecycleStress(pluginAlloc, worldAlloc, accounting, stats)) {
        return 1;
    }
    if (!RunFixedStepFailStopAndInputStress(pluginAlloc, inputAlloc, stats)) {
        return 1;
    }
    if (!RunSealHitstopAndCheckpointStress(pluginAlloc, worldAlloc, stats)) {
        return 1;
    }

    const MemoryGlobalStats global = accounting.Global();
    const MemoryDomainStats worldStats = accounting.Stats(worldDomain);
    const MemoryDomainStats pluginStats = accounting.Stats(pluginDomain);
    const MemoryDomainStats inputStats = accounting.Stats(inputDomain);

    const bool zeroLeaks =
        (worldAlloc.ActiveCount() == 0) && (worldAlloc.ActiveBytes() == 0) &&
        (worldAlloc.TotalAllocs() == worldAlloc.TotalFrees()) && (worldAlloc.TotalAllocs() > 0) &&
        (worldAlloc.InvalidDeallocs() == 0) && (worldAlloc.CrossContextDeallocs() == 0) &&
        (pluginAlloc.ActiveCount() == 0) && (pluginAlloc.ActiveBytes() == 0) &&
        (pluginAlloc.TotalAllocs() == pluginAlloc.TotalFrees()) && (pluginAlloc.TotalAllocs() > 0) &&
        (pluginAlloc.InvalidDeallocs() == 0) && (pluginAlloc.CrossContextDeallocs() == 0) &&
        (inputAlloc.ActiveCount() == 0) && (inputAlloc.ActiveBytes() == 0) &&
        (inputAlloc.TotalAllocs() == inputAlloc.TotalFrees()) && (inputAlloc.TotalAllocs() > 0) &&
        (inputAlloc.InvalidDeallocs() == 0) && (inputAlloc.CrossContextDeallocs() == 0) &&
        (global.activeBytes == 0) && (global.reservedBytes == 0) && (global.pendingFreeBytes == 0) &&
        (worldStats.allocationCount == worldStats.releaseCount) &&
        (pluginStats.allocationCount == pluginStats.releaseCount) &&
        (inputStats.allocationCount == inputStats.releaseCount);

    if (!zeroLeaks) {
        fprintf(stderr,
                "FAIL: leak or accounting mismatch! world(active=%llu, alloc=%llu, free=%llu) "
                "plugin(active=%llu, alloc=%llu, free=%llu) input(active=%llu, alloc=%llu, free=%llu) "
                "global(active=%llu, reserved=%llu, pending=%llu)\n",
                static_cast<unsigned long long>(worldAlloc.ActiveCount()),
                static_cast<unsigned long long>(worldAlloc.TotalAllocs()),
                static_cast<unsigned long long>(worldAlloc.TotalFrees()),
                static_cast<unsigned long long>(pluginAlloc.ActiveCount()),
                static_cast<unsigned long long>(pluginAlloc.TotalAllocs()),
                static_cast<unsigned long long>(pluginAlloc.TotalFrees()),
                static_cast<unsigned long long>(inputAlloc.ActiveCount()),
                static_cast<unsigned long long>(inputAlloc.TotalAllocs()),
                static_cast<unsigned long long>(inputAlloc.TotalFrees()),
                static_cast<unsigned long long>(global.activeBytes),
                static_cast<unsigned long long>(global.reservedBytes),
                static_cast<unsigned long long>(global.pendingFreeBytes));
        return 1;
    }

    printf("FUZZ03_PASS deferred_cycles=%llu deferred_committed=%llu deferred_overflows=%llu "
           "event_cycles=%llu event_overflows=%llu lifecycle_cycles=%llu reinit_cycles=%llu "
           "mid_build_recovered=%llu cancel_recovered=%llu unload_guards=%llu graph_faults=%llu "
           "oom_recovered=%llu refcount_snaps=%llu failstop_recovered=%llu seal_rollbacks=%llu "
           "deferred_shutdowns=%llu timescale_checks=%llu step_checkpoints=%llu clock_checks=%llu "
           "input_checks=%llu checks=%llu "
           "world_allocs=%llu world_frees=%llu plugin_allocs=%llu plugin_frees=%llu "
           "input_allocs=%llu input_frees=%llu "
           "peak_active_bytes=%llu active_bytes=%llu reserved_bytes=%llu failures_recorded=%llu\n",
           static_cast<unsigned long long>(stats.deferredCycles),
           static_cast<unsigned long long>(stats.deferredCommandsCommitted),
           static_cast<unsigned long long>(stats.deferredOverflowsRejected),
           static_cast<unsigned long long>(stats.eventCycles),
           static_cast<unsigned long long>(stats.eventOverflowsRejected),
           static_cast<unsigned long long>(stats.lifecycleCycles),
           static_cast<unsigned long long>(stats.reinitCycles),
           static_cast<unsigned long long>(stats.midBuildFailuresRecovered),
           static_cast<unsigned long long>(stats.cancelUnwindsRecovered),
           static_cast<unsigned long long>(stats.unloadGuardsVerified),
           static_cast<unsigned long long>(stats.graphFaultsRejected),
           static_cast<unsigned long long>(stats.oomFaultsRecovered),
           static_cast<unsigned long long>(stats.refcountSnapshotsVerified),
           static_cast<unsigned long long>(stats.failStopRecovered),
           static_cast<unsigned long long>(stats.sealRollbacksVerified),
           static_cast<unsigned long long>(stats.deferredShutdownsVerified),
           static_cast<unsigned long long>(stats.timescaleChecksVerified),
           static_cast<unsigned long long>(stats.stepCheckpointsVerified),
           static_cast<unsigned long long>(stats.clockChecksVerified),
           static_cast<unsigned long long>(stats.inputChecksVerified),
           static_cast<unsigned long long>(g_checksPassed),
           static_cast<unsigned long long>(worldAlloc.TotalAllocs()),
           static_cast<unsigned long long>(worldAlloc.TotalFrees()),
           static_cast<unsigned long long>(pluginAlloc.TotalAllocs()),
           static_cast<unsigned long long>(pluginAlloc.TotalFrees()),
           static_cast<unsigned long long>(inputAlloc.TotalAllocs()),
           static_cast<unsigned long long>(inputAlloc.TotalFrees()),
           static_cast<unsigned long long>(global.peakActiveBytes),
           static_cast<unsigned long long>(global.activeBytes),
           static_cast<unsigned long long>(global.reservedBytes),
           static_cast<unsigned long long>(global.failureCount));
    return 0;
}
