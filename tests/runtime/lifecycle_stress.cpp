// FUZZ-03: DeferredQueue / EventQueue saturation + zero-loss retry stress test,
// EngineApp / EffectScope / ServiceRegistry / EventCounterPlugin mid-build failure,
// pending-callback unload guard, OOM fault injection, and exact zero-leak accounting.
// Strict ADR-0012 no-STL compliance.

#include <runner.hpp>
#include <world/world.hpp>

#include <new>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::runtime_stress {
namespace {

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
    } while (0)

struct StressStats {
    uint64_t deferredCycles = 0;
    uint64_t deferredCommandsCommitted = 0;
    uint64_t deferredOverflowsRejected = 0;
    uint64_t eventCycles = 0;
    uint64_t eventOverflowsRejected = 0;
    uint64_t lifecycleCycles = 0;
    uint64_t midBuildFailuresRecovered = 0;
    uint64_t cancelUnwindsRecovered = 0;
    uint64_t unloadGuardsVerified = 0;
    uint64_t graphFaultsRejected = 0;
    uint64_t oomFaultsRecovered = 0;
    uint64_t refcountSnapshotsVerified = 0;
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

    // 1C. Timeline Emit saturation stops step cleanly without publishing overflow.
    {
        Result<WorldKey> created = manager.Create();
        CHECK_TRUE(created.IsOk(), "Create world for Timeline EventQueue overflow");
        SceneWorld* world = manager.Find(created.Value());
        struct EmitCtx {
            SceneWorld* world = nullptr;
            bool overflowRejected = false;
        } emitCtx{world, false};
        world->time.onStage = Callback<void(Stage)>{
            [](void* ctx, Stage stage) {
                if (stage != Stage::FixedUpdate) {
                    return;
                }
                EmitCtx* c = static_cast<EmitCtx*>(ctx);
                for (unsigned i = 0; i < kEventCap; ++i) {
                    (void)c->world->time.Emit({{1, 2, 0, i + 1u, 0}, static_cast<int32_t>(i)});
                }
                Result<void> overflow = c->world->time.Emit({{1, 2, 0, 999, 0}, 1});
                c->overflowRejected = (!overflow && overflow.Code() == ErrorCode::OutOfCapacity);
            },
            &emitCtx};
        Result<void> stepRes = world->time.StepFixedTicks(*world, 1);
        CHECK_TRUE(!stepRes && emitCtx.overflowRejected && world->time.FailedTick() == 1,
                   "Timeline must halt tick on EventQueue OutOfCapacity");
        ++stats.eventOverflowsRejected;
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
    if (rootDomain == kInvalidMemoryDomain || worldDomain == kInvalidMemoryDomain ||
        pluginDomain == kInvalidMemoryDomain) {
        fprintf(stderr, "FAIL: CreateDomain failed\n");
        return 1;
    }

    TrackedAllocator worldAlloc(accounting, worldDomain);
    TrackedAllocator pluginAlloc(accounting, pluginDomain);
    StressStats stats;

    if (!RunQueueSaturationStress(worldAlloc, stats)) {
        return 1;
    }
    if (!RunPluginLifecycleStress(pluginAlloc, worldAlloc, accounting, stats)) {
        return 1;
    }

    const MemoryGlobalStats global = accounting.Global();
    const MemoryDomainStats worldStats = accounting.Stats(worldDomain);
    const MemoryDomainStats pluginStats = accounting.Stats(pluginDomain);

    const bool zeroLeaks =
        (worldAlloc.ActiveCount() == 0) && (worldAlloc.ActiveBytes() == 0) &&
        (worldAlloc.TotalAllocs() == worldAlloc.TotalFrees()) && (worldAlloc.TotalAllocs() > 0) &&
        (worldAlloc.InvalidDeallocs() == 0) && (worldAlloc.CrossContextDeallocs() == 0) &&
        (pluginAlloc.ActiveCount() == 0) && (pluginAlloc.ActiveBytes() == 0) &&
        (pluginAlloc.TotalAllocs() == pluginAlloc.TotalFrees()) && (pluginAlloc.TotalAllocs() > 0) &&
        (pluginAlloc.InvalidDeallocs() == 0) && (pluginAlloc.CrossContextDeallocs() == 0) &&
        (global.activeBytes == 0) && (global.reservedBytes == 0) && (global.pendingFreeBytes == 0) &&
        (worldStats.allocationCount == worldStats.releaseCount) &&
        (pluginStats.allocationCount == pluginStats.releaseCount);

    if (!zeroLeaks) {
        fprintf(stderr,
                "FAIL: leak or accounting mismatch! world(active=%llu, alloc=%llu, free=%llu) "
                "plugin(active=%llu, alloc=%llu, free=%llu) global(active=%llu, reserved=%llu, pending=%llu)\n",
                static_cast<unsigned long long>(worldAlloc.ActiveCount()),
                static_cast<unsigned long long>(worldAlloc.TotalAllocs()),
                static_cast<unsigned long long>(worldAlloc.TotalFrees()),
                static_cast<unsigned long long>(pluginAlloc.ActiveCount()),
                static_cast<unsigned long long>(pluginAlloc.TotalAllocs()),
                static_cast<unsigned long long>(pluginAlloc.TotalFrees()),
                static_cast<unsigned long long>(global.activeBytes),
                static_cast<unsigned long long>(global.reservedBytes),
                static_cast<unsigned long long>(global.pendingFreeBytes));
        return 1;
    }

    printf("FUZZ03_PASS deferred_cycles=%llu deferred_committed=%llu deferred_overflows=%llu "
           "event_cycles=%llu event_overflows=%llu lifecycle_cycles=%llu mid_build_recovered=%llu "
           "cancel_recovered=%llu unload_guards=%llu graph_faults=%llu oom_recovered=%llu "
           "refcount_snaps=%llu world_allocs=%llu world_frees=%llu plugin_allocs=%llu plugin_frees=%llu "
           "peak_active_bytes=%llu active_bytes=%llu reserved_bytes=%llu failures_recorded=%llu\n",
           static_cast<unsigned long long>(stats.deferredCycles),
           static_cast<unsigned long long>(stats.deferredCommandsCommitted),
           static_cast<unsigned long long>(stats.deferredOverflowsRejected),
           static_cast<unsigned long long>(stats.eventCycles),
           static_cast<unsigned long long>(stats.eventOverflowsRejected),
           static_cast<unsigned long long>(stats.lifecycleCycles),
           static_cast<unsigned long long>(stats.midBuildFailuresRecovered),
           static_cast<unsigned long long>(stats.cancelUnwindsRecovered),
           static_cast<unsigned long long>(stats.unloadGuardsVerified),
           static_cast<unsigned long long>(stats.graphFaultsRejected),
           static_cast<unsigned long long>(stats.oomFaultsRecovered),
           static_cast<unsigned long long>(stats.refcountSnapshotsVerified),
           static_cast<unsigned long long>(worldAlloc.TotalAllocs()),
           static_cast<unsigned long long>(worldAlloc.TotalFrees()),
           static_cast<unsigned long long>(pluginAlloc.TotalAllocs()),
           static_cast<unsigned long long>(pluginAlloc.TotalFrees()),
           static_cast<unsigned long long>(global.peakActiveBytes),
           static_cast<unsigned long long>(global.activeBytes),
           static_cast<unsigned long long>(global.reservedBytes),
           static_cast<unsigned long long>(global.failureCount));
    return 0;
}
