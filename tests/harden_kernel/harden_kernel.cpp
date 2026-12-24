// Kernel Module DAG & Lifecycle hardening and property regression suite.
// Covers:
//   1. DAG_TOPOLOGY: 24 permutations of Diamond DAG + multi-diamond 16-node + 32-node kMaxNodes boundary,
//      deterministic tie-breaking, dependency service visibility during Build & reverse Shutdown, LIFO cleanups.
//   2. DAG_MALFORMED: self-loop, 2/3/4-cycles with upstream roots & blocked downstream tails (closed-loop
//      diagnostic never blames blocked downstream nodes), missing deps, duplicates, bad descriptors, bad config/host.
//   3. MID_INIT_ROLLBACK: exhaustive rollback matrix across every node k=0..7 and failure points (pre-effect,
//      mid-effect, post-effect, CancelStartup, EffectScope capacity exhaustion, and deterministic OOM including
//      post-Build JobSystem::Start failure), verifying zero leaks, exact reverse unwind, and same-app retry.
//   4. CONTRACT_GUARDS: ServiceRegistry generation guard, lock enforcement, transactional full-scope rejection,
//      EffectScope re-entrancy & Track-during-DisposeAll guard, 7-Stage ordering + headless filtering + Tick
//      accumulator/backlog/pause, 64-slot stage/event capacity limits, Token epoch & TryEnter/Leave drain gate.
//   5. RELOAD_200X: 200 full reload cycles (mixed same-app re-init + fresh-app recreate + periodic mid-init
//      fault recovery + multi-diamond 8-plugin DAGs), verifying 0 Foundation leaks and bounded peak memory.
// Strict ADR-0012 zero-STL C++20 compliance.

#include <kernel.hpp>

#include <limits>
#include <math.h>
#include <new>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

namespace nova::harden_kernel {
namespace {

constexpr uint64_t kFnvOffset = UINT64_C(14695981039346656037);
constexpr uint64_t kFnvPrime = UINT64_C(1099511628211);

struct Hasher {
    uint64_t value = kFnvOffset;

    void MixU64(uint64_t v) noexcept {
        for (unsigned i = 0; i < 8; ++i) {
            value ^= static_cast<uint8_t>((v >> (i * 8u)) & 0xFFu);
            value *= kFnvPrime;
        }
    }

    void MixBytes(const void* data, size_t size) noexcept {
        const auto* bytes = static_cast<const uint8_t*>(data);
        for (size_t i = 0; i < size; ++i) {
            value ^= bytes[i];
            value *= kFnvPrime;
        }
    }

    void MixStr(StringView sv) noexcept {
        MixU64(static_cast<uint64_t>(sv.Size()));
        if (!sv.IsEmpty()) {
            MixBytes(sv.Data(), sv.Size());
        }
    }
};

struct RunnerState {
    uint64_t checks = 0;
    uint64_t failures = 0;
};

RunnerState g_runner{};

#define CHECK(cond, msg)                                                                                               \
    do {                                                                                                               \
        ++g_runner.checks;                                                                                             \
        if (!(cond)) {                                                                                                 \
            ++g_runner.failures;                                                                                       \
            fprintf(stderr, "FAIL [%s:%d] %s\n", __FILE__, __LINE__, msg);                                             \
            return false;                                                                                              \
        }                                                                                                              \
    } while (0)

// ============================================================================
// Tracked Foundation IAllocator with MemoryAccounting + deterministic OOM hook
// ============================================================================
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

    [[nodiscard]] bool FailWasTriggered() const noexcept {
        return !m_failArmed && m_triggeredThisArm;
    }

    void ResetArmTrigger() noexcept {
        m_triggeredThisArm = false;
    }

    void* Allocate(size_t sizeBytes, size_t alignment) noexcept override {
        if (m_failArmed) {
            if (m_failCountdown == 0) {
                m_failArmed = false;
                m_triggeredThisArm = true;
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
    uint64_t CrossDeallocs() const noexcept {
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
    bool m_triggeredThisArm = false;
    uint32_t m_failCountdown = 0;
    uint64_t m_injectedFailures = 0;
};

template <class T, class... Args>
Unique<IPlugin> OwnPlugin(TrackedAllocator& alloc, Args&&... args) {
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

// ============================================================================
// Type-safe 32-slot ServiceBank (zero strict-aliasing violations, zero STL)
// ============================================================================
template <unsigned Tag>
struct TaggedService {
    uint32_t tag = Tag;
    uint32_t stamp = 0;
};

template <unsigned N>
struct ServiceSlot : ServiceSlot<N - 1> {
    TaggedService<N - 1> svc{};
};

template <>
struct ServiceSlot<0> {};

struct ServiceBank : ServiceSlot<jobs::kMaxNodes> {};

struct ServiceOps {
    Result<void> (*registerFn)(ServiceRegistry&, ServiceBank&, EffectScope&, uint32_t stamp) = nullptr;
    bool (*findAndVerifyFn)(const ServiceRegistry&, uint32_t expectedTag) = nullptr;
    bool (*eraseFn)(ServiceRegistry&) = nullptr;
};

template <unsigned Tag>
Result<void> RegisterSlot(ServiceRegistry& reg, ServiceBank& bank, EffectScope& scope, uint32_t stamp) {
    TaggedService<Tag>& slot = static_cast<ServiceSlot<Tag + 1>&>(bank).svc;
    slot.tag = Tag;
    slot.stamp = stamp;
    return reg.Register(&slot, scope);
}

template <unsigned Tag>
bool FindAndVerifySlot(const ServiceRegistry& reg, uint32_t expectedTag) {
    const TaggedService<Tag>* found = reg.Find<TaggedService<Tag>>();
    return found != nullptr && found->tag == expectedTag;
}

template <unsigned Tag>
bool EraseSlot(ServiceRegistry& reg) {
    return reg.Erase<TaggedService<Tag>>();
}

template <unsigned Tag>
constexpr ServiceOps MakeOps() {
    return {&RegisterSlot<Tag>, &FindAndVerifySlot<Tag>, &EraseSlot<Tag>};
}

const ServiceOps kServiceOps[jobs::kMaxNodes] = {
    MakeOps<0>(),  MakeOps<1>(),  MakeOps<2>(),  MakeOps<3>(),  MakeOps<4>(),  MakeOps<5>(),  MakeOps<6>(),
    MakeOps<7>(),  MakeOps<8>(),  MakeOps<9>(),  MakeOps<10>(), MakeOps<11>(), MakeOps<12>(), MakeOps<13>(),
    MakeOps<14>(), MakeOps<15>(), MakeOps<16>(), MakeOps<17>(), MakeOps<18>(), MakeOps<19>(), MakeOps<20>(),
    MakeOps<21>(), MakeOps<22>(), MakeOps<23>(), MakeOps<24>(), MakeOps<25>(), MakeOps<26>(), MakeOps<27>(),
    MakeOps<28>(), MakeOps<29>(), MakeOps<30>(), MakeOps<31>(),
};

// ============================================================================
// Unified lifecycle trace & reusable DAG plugin
// ============================================================================
enum class TraceKind : uint8_t {
    Build = 1,
    Shutdown = 2,
    Cleanup = 3,
    Stage = 4,
    Event = 5,
};

struct TraceRecord {
    TraceKind kind = TraceKind::Build;
    uint32_t nodeId = 0;
    uint32_t detail = 0;
};

struct LifecycleTrace {
    static constexpr size_t kCap = 512;
    FixedArray<TraceRecord, kCap> records;
    size_t count = 0;
    int32_t livePlugins = 0;
    int32_t livePayloads = 0;
    uint32_t buildCount[jobs::kMaxNodes]{};
    uint32_t shutdownCount[jobs::kMaxNodes]{};
    uint32_t buildOrder[jobs::kMaxNodes]{};
    unsigned buildOrderLen = 0;
    uint32_t shutdownOrder[jobs::kMaxNodes]{};
    unsigned shutdownOrderLen = 0;
    bool serviceVisibilityError = false;

    void ClearRun() noexcept {
        count = 0;
        buildOrderLen = 0;
        shutdownOrderLen = 0;
        serviceVisibilityError = false;
        memset(buildCount, 0, sizeof(buildCount));
        memset(shutdownCount, 0, sizeof(shutdownCount));
    }

    void Push(TraceKind kind, uint32_t nodeId, uint32_t detail) noexcept {
        if (count < kCap) {
            records[count++] = {kind, nodeId, detail};
        }
    }

    void HashInto(Hasher& h) const noexcept {
        h.MixU64(static_cast<uint64_t>(count));
        for (size_t i = 0; i < count; ++i) {
            h.MixU64((static_cast<uint64_t>(records[i].kind) << 48u) | (static_cast<uint64_t>(records[i].nodeId) << 24u) |
                     static_cast<uint64_t>(records[i].detail));
        }
    }
};

enum class FaultMode : uint8_t {
    None = 0,
    FailPreEffect = 1,
    FailMidEffect = 2,
    FailAfterStage = 3,
    FailAfterEvent = 4,
    FailPostEffect = 5,
    CancelStartup = 6,
    ExhaustScope = 7,
};

struct PayloadSlot {
    TrackedAllocator* alloc = nullptr;
    void* ptr = nullptr;
    size_t bytes = 0;
    LifecycleTrace* trace = nullptr;
    uint32_t nodeId = 0;
    uint32_t cleanupTag = 0;
};

void ReleasePayload(void* ctx) {
    auto* slot = static_cast<PayloadSlot*>(ctx);
    if (slot->trace) {
        slot->trace->Push(TraceKind::Cleanup, slot->nodeId, slot->cleanupTag);
    }
    if (slot->ptr && slot->alloc) {
        (void)slot->alloc->Deallocate(slot->ptr, slot->bytes, 16);
        slot->ptr = nullptr;
        if (slot->trace) {
            --slot->trace->livePayloads;
        }
    }
}

struct NodeSpec {
    StringView name;
    uint32_t id = 0;
    uint32_t depIds[4]{};
    StringView depNames[4]{};
    unsigned depCount = 0;
    uint32_t dependentIds[4]{};
    unsigned dependentCount = 0;
    Stage stage = Stage::FixedUpdate;
    int32_t stageOrder = 0;
    size_t payload1Bytes = 96;
    size_t payload2Bytes = 64;
    bool registerSecondPayload = true;
    bool registerStage = true;
    bool registerEvent = true;
};

struct FaultControl {
    FaultMode mode[jobs::kMaxNodes]{};
    void Reset() noexcept {
        for (unsigned i = 0; i < jobs::kMaxNodes; ++i) {
            mode[i] = FaultMode::None;
        }
    }
};

class DagPlugin final : public IPlugin {
public:
    DagPlugin(NodeSpec spec, StringName eventId, TrackedAllocator& alloc, ServiceBank& bank, LifecycleTrace& trace,
              FaultControl* faults) noexcept
        : m_spec(spec),
          m_eventId(eventId),
          m_alloc(alloc),
          m_bank(bank),
          m_trace(trace),
          m_faults(faults) {
        ++m_trace.livePlugins;
    }

    ~DagPlugin() override {
        --m_trace.livePlugins;
    }

    StringView Name() const override {
        return m_spec.name;
    }

    Span<const StringView> Dependencies() const override {
        return {m_spec.depNames, m_spec.depCount};
    }

    Result<void> Build(PluginContext& ctx) override {
        ++m_trace.buildCount[m_spec.id];
        if (m_trace.buildOrderLen < jobs::kMaxNodes) {
            m_trace.buildOrder[m_trace.buildOrderLen++] = m_spec.id;
        }
        m_trace.Push(TraceKind::Build, m_spec.id, 0);

        // Verify every declared dependency's service is already visible during Build().
        for (unsigned d = 0; d < m_spec.depCount; ++d) {
            const uint32_t depId = m_spec.depIds[d];
            if (!kServiceOps[depId].findAndVerifyFn(ctx.Services(), depId)) {
                m_trace.serviceVisibilityError = true;
                return Error{ErrorCode::MissingDependency, "HardenKernel", "dep service invisible in Build"};
            }
        }

        const FaultMode mode = m_faults ? m_faults->mode[m_spec.id] : FaultMode::None;
        if (mode == FaultMode::FailPreEffect) {
            return Error{ErrorCode::InternalError, "HardenKernel", "injected pre-effect failure"};
        }

        // Step 1: Allocate payload #1 and track cleanup #1.
        if (m_spec.payload1Bytes > 0) {
            void* p1 = m_alloc.Allocate(m_spec.payload1Bytes, 16);
            if (!p1) {
                return Error{ErrorCode::OutOfMemory, "HardenKernel", "payload1 alloc"};
            }
            memset(p1, static_cast<int>(0x10u + (m_spec.id & 0x3Fu)), m_spec.payload1Bytes);
            ++m_trace.livePayloads;
            m_payload1 = {&m_alloc, p1, m_spec.payload1Bytes, &m_trace, m_spec.id, 1};
            Result<void> t1 = ctx.Scope().Track({&ReleasePayload, &m_payload1});
            if (!t1) {
                ReleasePayload(&m_payload1);
                return t1;
            }
        }

        // Step 2: Register own service into ServiceRegistry.
        Result<void> regSvc = kServiceOps[m_spec.id].registerFn(ctx.Services(), m_bank, ctx.Scope(), m_spec.id + 100u);
        if (!regSvc) {
            return regSvc;
        }

        if (mode == FaultMode::FailMidEffect) {
            return Error{ErrorCode::InternalError, "HardenKernel", "injected mid-effect failure"};
        }

        // Step 3: Register StageSystem (allocates String copy in host.memory).
        if (m_spec.registerStage) {
            m_stageCtx = {&m_trace, m_spec.id};
            Result<void> regStage = ctx.RegisterStageSystem(
                m_spec.stage, m_spec.name,
                Callback<void(float)>{
                    [](void* c, float) {
                        auto* sc = static_cast<CallbackCtx*>(c);
                        sc->trace->Push(TraceKind::Stage, sc->nodeId, 1);
                    },
                    &m_stageCtx},
                m_spec.stageOrder);
            if (!regStage) {
                return regStage;
            }
        }

        if (mode == FaultMode::FailAfterStage) {
            return Error{ErrorCode::InternalError, "HardenKernel", "injected post-stage failure"};
        }

        // Step 4: Subscribe control event.
        if (m_spec.registerEvent && m_eventId.IsValid()) {
            m_eventCtx = {&m_trace, m_spec.id};
            Result<void> subEvt = ctx.SubscribeControlEvent(
                m_eventId, Callback<void(Span<const uint8_t>)>{
                               [](void* c, Span<const uint8_t> payload) {
                                   auto* ec = static_cast<CallbackCtx*>(c);
                                   ec->trace->Push(TraceKind::Event, ec->nodeId, static_cast<uint32_t>(payload.Size()));
                               },
                               &m_eventCtx});
            if (!subEvt) {
                return subEvt;
            }
        }

        if (mode == FaultMode::FailAfterEvent) {
            return Error{ErrorCode::InternalError, "HardenKernel", "injected post-event failure"};
        }

        // Step 5: Allocate payload #2 and track cleanup #2.
        if (m_spec.registerSecondPayload && m_spec.payload2Bytes > 0) {
            void* p2 = m_alloc.Allocate(m_spec.payload2Bytes, 16);
            if (!p2) {
                return Error{ErrorCode::OutOfMemory, "HardenKernel", "payload2 alloc"};
            }
            memset(p2, static_cast<int>(0x80u + (m_spec.id & 0x3Fu)), m_spec.payload2Bytes);
            ++m_trace.livePayloads;
            m_payload2 = {&m_alloc, p2, m_spec.payload2Bytes, &m_trace, m_spec.id, 2};
            Result<void> t2 = ctx.Scope().Track({&ReleasePayload, &m_payload2});
            if (!t2) {
                ReleasePayload(&m_payload2);
                return t2;
            }
        }

        if (mode == FaultMode::ExhaustScope) {
            // Fill remaining EffectScope slots up to EffectScope::kDefaultCapacity (64),
            // then expect the 65th to fail OutOfCapacity.
            unsigned extraIdx = 0;
            while (ctx.Scope().TrackedCount() < EffectScope::kDefaultCapacity &&
                   extraIdx < EffectScope::kDefaultCapacity) {
                m_extraCtx[extraIdx] = {&m_trace, m_spec.id, 100u + extraIdx};
                Result<void> tr = ctx.Scope().Track({&RecordExtraCleanup, &m_extraCtx[extraIdx]});
                if (!tr) {
                    return tr;
                }
                ++extraIdx;
            }
            m_overflowCtx = {&m_trace, m_spec.id, 999u};
            return ctx.Scope().Track({&RecordExtraCleanup, &m_overflowCtx});
        }

        if (mode == FaultMode::FailPostEffect) {
            return Error{ErrorCode::InternalError, "HardenKernel", "injected post-effect failure"};
        }
        if (mode == FaultMode::CancelStartup) {
            ctx.CancelStartup();
        }
        return {};
    }

    void Shutdown(PluginContext& ctx) override {
        ++m_trace.shutdownCount[m_spec.id];
        if (m_trace.shutdownOrderLen < jobs::kMaxNodes) {
            m_trace.shutdownOrder[m_trace.shutdownOrderLen++] = m_spec.id;
        }
        m_trace.Push(TraceKind::Shutdown, m_spec.id, 0);

        // During Shutdown(), all dependencies' services MUST still be alive!
        for (unsigned d = 0; d < m_spec.depCount; ++d) {
            const uint32_t depId = m_spec.depIds[d];
            if (!kServiceOps[depId].findAndVerifyFn(ctx.Services(), depId)) {
                m_trace.serviceVisibilityError = true;
            }
        }
        // And all dependents (nodes that depended on us) MUST already have disposed their services!
        for (unsigned u = 0; u < m_spec.dependentCount; ++u) {
            const uint32_t userId = m_spec.dependentIds[u];
            if (kServiceOps[userId].findAndVerifyFn(ctx.Services(), userId)) {
                m_trace.serviceVisibilityError = true;
            }
        }
    }

private:
    struct CallbackCtx {
        LifecycleTrace* trace = nullptr;
        uint32_t nodeId = 0;
    };
    struct ExtraCtx {
        LifecycleTrace* trace = nullptr;
        uint32_t nodeId = 0;
        uint32_t tag = 0;
    };
    static void RecordExtraCleanup(void* c) {
        auto* ex = static_cast<ExtraCtx*>(c);
        ex->trace->Push(TraceKind::Cleanup, ex->nodeId, ex->tag);
    }

    NodeSpec m_spec{};
    StringName m_eventId;
    TrackedAllocator& m_alloc;
    ServiceBank& m_bank;
    LifecycleTrace& m_trace;
    FaultControl* m_faults = nullptr;
    PayloadSlot m_payload1{};
    PayloadSlot m_payload2{};
    CallbackCtx m_stageCtx{};
    CallbackCtx m_eventCtx{};
    ExtraCtx m_extraCtx[EffectScope::kDefaultCapacity]{};
    ExtraCtx m_overflowCtx{};
};

class MinimalPlugin final : public IPlugin {
public:
    MinimalPlugin(StringView name, Span<const StringView> deps, uint32_t* buildCounter = nullptr) noexcept
        : m_name(name),
          m_depCount(deps.Size() <= 4 ? static_cast<unsigned>(deps.Size()) : 4u),
          m_buildCounter(buildCounter) {
        for (unsigned i = 0; i < m_depCount; ++i) {
            m_deps[i] = deps[i];
        }
    }

    StringView Name() const override {
        return m_name;
    }

    Span<const StringView> Dependencies() const override {
        return {m_deps, m_depCount};
    }

    Result<void> Build(PluginContext&) override {
        if (m_buildCounter) {
            ++(*m_buildCounter);
        }
        return {};
    }

private:
    StringView m_name;
    StringView m_deps[4]{};
    unsigned m_depCount = 0;
    uint32_t* m_buildCounter = nullptr;
};

// ============================================================================
// Suite 1: DAG_TOPOLOGY (Diamond 24 perms + Multi-Diamond 16 + 32-Node Limit)
// ============================================================================
bool RunSuiteDagTopology(TrackedAllocator& alloc, StringName pulseEvent, uint64_t& outHash, uint32_t& outCases) {
    Hasher h;
    outCases = 0;

    // 1A. All 24 permutations of Diamond DAG: A <- {B, C} <- D
    // Indices: 0=A, 1=B, 2=C, 3=D
    NodeSpec diamond[4]{};
    diamond[0] = {"A", 0, {}, {}, 0, {1, 2}, 2, Stage::First, 10, 80, 48, true, true, true};
    diamond[1] = {"B", 1, {0}, {"A"}, 1, {3}, 1, Stage::FixedUpdate, 20, 80, 48, true, true, true};
    diamond[2] = {"C", 2, {0}, {"A"}, 1, {3}, 1, Stage::FixedUpdate, 30, 80, 48, true, true, true};
    diamond[3] = {"D", 3, {1, 2}, {"B", "C"}, 2, {}, 0, Stage::PostUpdate, 40, 80, 48, true, true, true};

    unsigned perm[4] = {0, 1, 2, 3};
    unsigned permCount = 0;
    for (unsigned p0 = 0; p0 < 4; ++p0) {
        for (unsigned p1 = 0; p1 < 4; ++p1) {
            if (p1 == p0) {
                continue;
            }
            for (unsigned p2 = 0; p2 < 4; ++p2) {
                if (p2 == p0 || p2 == p1) {
                    continue;
                }
                const unsigned p3 = 6u - p0 - p1 - p2;
                perm[0] = p0;
                perm[1] = p1;
                perm[2] = p2;
                perm[3] = p3;
                ++permCount;

                const uint64_t baseAllocs = alloc.ActiveCount();
                const uint64_t baseBytes = alloc.ActiveBytes();
                {
                    pal::HeadlessHost host;
                    pal::PlatformHostServices hs = host.Services();
                    hs.memory = &alloc;
                    ServiceBank bank;
                    LifecycleTrace trace;

                    Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                    CHECK(static_cast<bool>(app), "diamond MakeUnique<EngineApp>");
                    CHECK(app->Inject(hs).IsOk(), "diamond Inject");

                    unsigned regPos[4]{};
                    for (unsigned idx = 0; idx < 4; ++idx) {
                        const unsigned node = perm[idx];
                        regPos[node] = idx;
                        CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, diamond[node], pulseEvent, alloc, bank, trace,
                                                                  nullptr))
                                  .IsOk(),
                              "diamond AddPlugin");
                    }

                    CHECK(app->Initialize().IsOk(), "diamond Initialize");
                    CHECK(app->Published() && !app->Stopped(), "diamond Published");
                    CHECK(app->Services() == 4, "diamond 4 services registered");
                    CHECK(!trace.serviceVisibilityError, "diamond Build service visibility");
                    CHECK(trace.buildOrderLen == 4, "diamond 4 builds");
                    CHECK(trace.buildOrder[0] == 0 && trace.buildOrder[3] == 3, "diamond A first, D last");
                    // Registration-order tie-breaking for B(1) vs C(2):
                    if (regPos[1] < regPos[2]) {
                        CHECK(trace.buildOrder[1] == 1 && trace.buildOrder[2] == 2, "diamond tie B before C");
                    } else {
                        CHECK(trace.buildOrder[1] == 2 && trace.buildOrder[2] == 1, "diamond tie C before B");
                    }

                    const uint8_t payload[2] = {0xCA, 0xFE};
                    app->Emit(pulseEvent, {payload, 2});
                    CHECK(app->StepFixedTicks(1).IsOk(), "diamond StepFixedTicks");

                    app->Shutdown();
                    CHECK(app->Stopped() && !app->Published(), "diamond Stopped");
                    CHECK(app->Services() == 0 && app->Effects() == 0, "diamond zero services/effects");
                    CHECK(!trace.serviceVisibilityError, "diamond Shutdown reverse service visibility");
                    CHECK(trace.shutdownOrderLen == 4, "diamond 4 shutdowns");
                    for (unsigned k = 0; k < 4; ++k) {
                        CHECK(trace.shutdownOrder[k] == trace.buildOrder[3u - k], "diamond exact reverse teardown");
                    }

                    // Verify per-plugin Shutdown immediately precedes LIFO cleanups (2 then 1).
                    unsigned shSeen = 0;
                    for (size_t r = 0; r < trace.count; ++r) {
                        if (trace.records[r].kind == TraceKind::Shutdown) {
                            const uint32_t nid = trace.records[r].nodeId;
                            CHECK(r + 2 < trace.count, "diamond cleanup records follow Shutdown");
                            CHECK(trace.records[r + 1].kind == TraceKind::Cleanup &&
                                      trace.records[r + 1].nodeId == nid && trace.records[r + 1].detail == 2,
                                  "diamond LIFO cleanup #2 first");
                            CHECK(trace.records[r + 2].kind == TraceKind::Cleanup &&
                                      trace.records[r + 2].nodeId == nid && trace.records[r + 2].detail == 1,
                                  "diamond LIFO cleanup #1 second");
                            ++shSeen;
                        }
                    }
                    CHECK(shSeen == 4, "diamond 4 shutdown+cleanup groups");

                    // Idempotent duplicate Shutdown
                    app->Shutdown();
                    for (unsigned k = 0; k < 4; ++k) {
                        CHECK(trace.shutdownCount[k] == 1, "diamond Shutdown called once");
                    }
                    CHECK(trace.livePayloads == 0, "diamond 0 live payloads");
                    trace.HashInto(h);
                    CHECK(host.heap.ActiveCount() == 0 && host.heap.ActiveBytes() == 0, "diamond host heap 0 leaks");
                }
                CHECK(alloc.ActiveCount() == baseAllocs && alloc.ActiveBytes() == baseBytes, "diamond alloc balanced");
                ++outCases;
            }
        }
    }
    CHECK(permCount == 24, "tested all 24 diamond permutations");

    // 1B. 16-node Multi-Diamond DAG (registered in reverse order 15..0)
    {
        static const char* const kNames16[16] = {
            "M00", "M01", "M02", "M03", "M04", "M05", "M06", "M07",
            "M08", "M09", "M10", "M11", "M12", "M13", "M14", "M15",
        };
        NodeSpec nodes[16]{};
        for (unsigned i = 0; i < 16; ++i) {
            nodes[i].name = kNames16[i];
            nodes[i].id = i;
            nodes[i].stage = static_cast<Stage>(i % 7u);
            nodes[i].stageOrder = static_cast<int32_t>(i * 3u);
            nodes[i].payload1Bytes = 64 + (i % 4u) * 16u;
            nodes[i].payload2Bytes = 32 + (i % 3u) * 16u;
        }
        auto addEdge = [&](unsigned child, unsigned dep) {
            nodes[child].depIds[nodes[child].depCount] = dep;
            nodes[child].depNames[nodes[child].depCount] = kNames16[dep];
            ++nodes[child].depCount;
            nodes[dep].dependentIds[nodes[dep].dependentCount++] = child;
        };
        // Tier 1 -> Root(0): 1,2,3,4
        addEdge(1, 0);
        addEdge(2, 0);
        addEdge(3, 0);
        addEdge(4, 0);
        // Tier 2 cross-wired diamonds: 5->{1,2}, 6->{2,3}, 7->{3,4}, 8->{1,4}, 9->{1,3}, 10->{2,4}
        addEdge(5, 1);
        addEdge(5, 2);
        addEdge(6, 2);
        addEdge(6, 3);
        addEdge(7, 3);
        addEdge(7, 4);
        addEdge(8, 1);
        addEdge(8, 4);
        addEdge(9, 1);
        addEdge(9, 3);
        addEdge(10, 2);
        addEdge(10, 4);
        // Tier 3: 11->{5,6}, 12->{6,7}, 13->{8,9}, 14->{9,10}
        addEdge(11, 5);
        addEdge(11, 6);
        addEdge(12, 6);
        addEdge(12, 7);
        addEdge(13, 8);
        addEdge(13, 9);
        addEdge(14, 9);
        addEdge(14, 10);
        // Tier 4 sink: 15->{11,12,13,14}
        addEdge(15, 11);
        addEdge(15, 12);
        addEdge(15, 13);
        addEdge(15, 14);

        const uint64_t baseAllocs = alloc.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            ServiceBank bank;
            LifecycleTrace trace;
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = false});
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "multi-diamond setup");
            for (int i = 15; i >= 0; --i) {
                CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, nodes[i], pulseEvent, alloc, bank, trace, nullptr))
                          .IsOk(),
                      "multi-diamond AddPlugin");
            }
            CHECK(app->Initialize().IsOk(), "multi-diamond Initialize");
            CHECK(app->Services() == 16 && !trace.serviceVisibilityError, "multi-diamond Build services");
            // Verify topological precedence for every edge.
            unsigned posOf[16]{};
            for (unsigned p = 0; p < 16; ++p) {
                posOf[trace.buildOrder[p]] = p;
            }
            for (unsigned i = 0; i < 16; ++i) {
                for (unsigned d = 0; d < nodes[i].depCount; ++d) {
                    CHECK(posOf[nodes[i].depIds[d]] < posOf[i], "multi-diamond topological order violated");
                }
            }
            app->Shutdown();
            CHECK(app->Stopped() && app->Services() == 0 && app->Effects() == 0, "multi-diamond Shutdown clean");
            CHECK(!trace.serviceVisibilityError, "multi-diamond Shutdown service visibility");
            CHECK(trace.shutdownOrderLen == 16, "multi-diamond 16 shutdowns");
            for (unsigned k = 0; k < 16; ++k) {
                CHECK(trace.shutdownOrder[k] == trace.buildOrder[15u - k], "multi-diamond exact reverse teardown");
            }
            CHECK(trace.livePayloads == 0, "multi-diamond 0 live payloads");
            trace.HashInto(h);
        }
        CHECK(alloc.ActiveCount() == baseAllocs, "multi-diamond alloc balanced");
        ++outCases;
    }

    // 1C. Exact kMaxNodes (32) boundary + 33rd plugin OutOfCapacity rejection without corruption
    {
        static const char* const kNames32[32] = {
            "N00", "N01", "N02", "N03", "N04", "N05", "N06", "N07", "N08", "N09", "N10",
            "N11", "N12", "N13", "N14", "N15", "N16", "N17", "N18", "N19", "N20", "N21",
            "N22", "N23", "N24", "N25", "N26", "N27", "N28", "N29", "N30", "N31",
        };
        NodeSpec nodes[32]{};
        for (unsigned i = 0; i < 32; ++i) {
            nodes[i].name = kNames32[i];
            nodes[i].id = i;
            nodes[i].stage = Stage::FixedUpdate;
            nodes[i].stageOrder = static_cast<int32_t>(i);
            nodes[i].payload1Bytes = 32;
            nodes[i].payload2Bytes = 0;
            nodes[i].registerSecondPayload = false;
            nodes[i].registerStage = (i < 16);
            nodes[i].registerEvent = (i < 16);
            if (i > 0) {
                // Layered binary diamond: depends on (i-1)/2 and if i>=3 also (i-1)
                const unsigned parent = (i - 1u) / 2u;
                nodes[i].depIds[0] = parent;
                nodes[i].depNames[0] = kNames32[parent];
                nodes[i].depCount = 1;
                if (nodes[parent].dependentCount < 4) {
                    nodes[parent].dependentIds[nodes[parent].dependentCount++] = i;
                }
            }
        }
        const uint64_t baseAllocs = alloc.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            ServiceBank bank;
            LifecycleTrace trace;
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "32-node setup");
            // Add in reverse order 31..0
            for (int i = 31; i >= 0; --i) {
                CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, nodes[i], pulseEvent, alloc, bank, trace, nullptr))
                          .IsOk(),
                      "32-node AddPlugin");
            }
            // 33rd plugin MUST be rejected with OutOfCapacity and leave the 32-node graph intact!
            Result<void> over = app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "N32_Overflow", Span<const StringView>{}));
            CHECK(!over && over.Code() == ErrorCode::OutOfCapacity, "33rd plugin rejected OutOfCapacity");

            CHECK(app->Initialize().IsOk(), "32-node Initialize succeeds after 33rd rejection");
            CHECK(app->Services() == 32 && trace.buildOrderLen == 32, "32-node all built");
            app->Shutdown();
            CHECK(app->Stopped() && app->Services() == 0 && app->Effects() == 0, "32-node Shutdown clean");
            CHECK(trace.shutdownOrderLen == 32 && !trace.serviceVisibilityError, "32-node reverse visibility");
            for (unsigned k = 0; k < 32; ++k) {
                CHECK(trace.shutdownOrder[k] == trace.buildOrder[31u - k], "32-node exact reverse teardown");
            }
            trace.HashInto(h);
        }
        CHECK(alloc.ActiveCount() == baseAllocs, "32-node alloc balanced");
        ++outCases;
    }

    outHash = h.value;
    return true;
}

// ============================================================================
// Suite 2: DAG_MALFORMED (Cycles, Blocked Tails, Missing Deps, Bad Inputs)
// ============================================================================
bool RunSuiteDagMalformed(TrackedAllocator& alloc, uint64_t& outHash, uint32_t& outCases) {
    Hasher h;
    outCases = 0;

    auto verifyClosedCycle = [&](const jobs::Chain& diag, Span<const StringView> allowedMembers,
                                 unsigned expectedLen) -> bool {
        CHECK(diag.size == expectedLen, "cycle diagnostic exact length");
        CHECK(diag.names[0] == diag.names[diag.size - 1], "cycle diagnostic must be closed loop");
        for (unsigned i = 0; i < diag.size; ++i) {
            bool inCycle = false;
            for (size_t m = 0; m < allowedMembers.Size(); ++m) {
                if (diag.names[i] == allowedMembers[m]) {
                    inCycle = true;
                    break;
                }
            }
            CHECK(inCycle, "cycle diagnostic must never include upstream or blocked downstream nodes");
            h.MixStr(diag.names[i]);
        }
        return true;
    };

    pal::HeadlessHost host;
    pal::PlatformHostServices hs = host.Services();
    hs.memory = &alloc;

    // 2A. Self-loop: Self -> Self
    {
        uint32_t builds = 0;
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "self-loop Inject");
        const StringView d[1] = {"Self"};
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "Self", Span<const StringView>(d, 1), &builds)).IsOk(),
              "self-loop AddPlugin");
        Result<void> r = app->Initialize();
        CHECK(!r && r.Code() == ErrorCode::CyclicDependency && builds == 0, "self-loop rejected before Build");
        const StringView members[1] = {"Self"};
        if (!verifyClosedCycle(app->Diagnostic(), {members, 1}, 2)) {
            return false;
        }
        h.MixU64(static_cast<uint64_t>(r.Code()));
        ++outCases;
    }

    // 2B. 2-cycle with upstream Root AND blocked downstream Tail & Leaf registered BEFORE cycle members!
    {
        uint32_t builds = 0;
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "2-cycle Inject");
        const StringView dLeaf[1] = {"BlockedTail"};
        const StringView dTail[1] = {"C1"};
        const StringView dC1[2] = {"Root", "C2"};
        const StringView dC2[1] = {"C1"};
        // Register BlockedLeaf & BlockedTail FIRST so DFS hits them before C1/C2!
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "BlockedLeaf", Span<const StringView>(dLeaf, 1), &builds))
                  .IsOk(),
              "add BlockedLeaf");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "BlockedTail", Span<const StringView>(dTail, 1), &builds))
                  .IsOk(),
              "add BlockedTail");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "Root", Span<const StringView>{}, &builds)).IsOk(),
              "add Root");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "C1", Span<const StringView>(dC1, 2), &builds)).IsOk(),
              "add C1");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "C2", Span<const StringView>(dC2, 1), &builds)).IsOk(),
              "add C2");

        Result<void> r = app->Initialize();
        CHECK(!r && r.Code() == ErrorCode::CyclicDependency && builds == 0, "2-cycle rejected before Build");
        const StringView members[2] = {"C1", "C2"};
        if (!verifyClosedCycle(app->Diagnostic(), {members, 2}, 3)) {
            return false;
        }
        h.MixU64(static_cast<uint64_t>(r.Code()));
        ++outCases;
    }

    // 2C. 3-cycle + valid diamond + downstream blocked fan-out
    {
        uint32_t builds = 0;
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "3-cycle Inject");
        const StringView dD1[1] = {"D0"};
        const StringView dD2[1] = {"D0"};
        const StringView dD3[2] = {"D1", "D2"};
        const StringView dOut[1] = {"CyA"};
        const StringView dCyA[1] = {"CyB"};
        const StringView dCyB[1] = {"CyC"};
        const StringView dCyC[2] = {"CyA", "D3"};
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "BlockedOut", Span<const StringView>(dOut, 1), &builds))
                  .IsOk(),
              "add BlockedOut");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "D0", Span<const StringView>{}, &builds)).IsOk(), "add D0");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "D1", Span<const StringView>(dD1, 1), &builds)).IsOk(),
              "add D1");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "D2", Span<const StringView>(dD2, 1), &builds)).IsOk(),
              "add D2");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "D3", Span<const StringView>(dD3, 2), &builds)).IsOk(),
              "add D3");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "CyA", Span<const StringView>(dCyA, 1), &builds)).IsOk(),
              "add CyA");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "CyB", Span<const StringView>(dCyB, 1), &builds)).IsOk(),
              "add CyB");
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "CyC", Span<const StringView>(dCyC, 2), &builds)).IsOk(),
              "add CyC");
        Result<void> r = app->Initialize();
        CHECK(!r && r.Code() == ErrorCode::CyclicDependency && builds == 0, "3-cycle rejected");
        const StringView members[3] = {"CyA", "CyB", "CyC"};
        if (!verifyClosedCycle(app->Diagnostic(), {members, 3}, 4)) {
            return false;
        }
        h.MixU64(static_cast<uint64_t>(r.Code()));
        ++outCases;
    }

    // 2D. Missing dependency (with exact diagnostic pair [consumer, missingProducer])
    {
        uint32_t builds = 0;
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "missing-dep Inject");
        const StringView dep[1] = {"GhostModule"};
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "Consumer", Span<const StringView>(dep, 1), &builds)).IsOk(),
              "add Consumer");
        Result<void> r = app->Initialize();
        CHECK(!r && r.Code() == ErrorCode::MissingDependency && builds == 0, "missing dep rejected");
        CHECK(app->Diagnostic().size == 2 && app->Diagnostic().names[0] == "Consumer" &&
                  app->Diagnostic().names[1] == "GhostModule",
              "missing dep diagnostic exact pair");
        h.MixStr(app->Diagnostic().names[0]);
        h.MixStr(app->Diagnostic().names[1]);
        ++outCases;
    }

    // 2E. Duplicate plugin, null plugin, empty name, embedded NUL, invalid UTF-8
    {
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "bad-desc Inject");
        Result<void> nullRes = app->AddPlugin({});
        CHECK(!nullRes && nullRes.Code() == ErrorCode::InvalidArgument, "null plugin rejected");

        Result<void> emptyRes = app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "", Span<const StringView>{}));
        CHECK(!emptyRes && emptyRes.Code() == ErrorCode::InvalidArgument, "empty name rejected");

        const char nulName[8] = {'B', 'a', 'd', '\0', 'N', 'a', 'm', 'e'};
        Result<void> nulRes =
            app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, StringView(nulName, 8), Span<const StringView>{}));
        CHECK(!nulRes && nulRes.Code() == ErrorCode::InvalidArgument, "embedded NUL name rejected");

        const char badUtf8[3] = {static_cast<char>(0xFF), static_cast<char>(0xFE), 'A'};
        Result<void> utfRes =
            app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, StringView(badUtf8, 3), Span<const StringView>{}));
        CHECK(!utfRes && utfRes.Code() == ErrorCode::InvalidArgument, "invalid UTF-8 name rejected");

        uint32_t okBuilds = 0;
        CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "ValidMod", Span<const StringView>{}, &okBuilds)).IsOk(),
              "add ValidMod");
        Result<void> dupRes = app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "ValidMod", Span<const StringView>{}));
        CHECK(!dupRes && dupRes.Code() == ErrorCode::AlreadyExists, "duplicate plugin rejected");

        // Graph remains valid and initializable after all rejections!
        CHECK(app->Initialize().IsOk() && okBuilds == 1, "app initializes cleanly after rejected adds");

        // State guards while Live: AddPlugin, Inject, Initialize must all fail InvalidState
        Result<void> liveAdd = app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "LateMod", Span<const StringView>{}));
        CHECK(!liveAdd && liveAdd.Code() == ErrorCode::InvalidState, "AddPlugin while Live rejected");
        Result<void> liveInj = app->Inject(hs);
        CHECK(!liveInj && liveInj.Code() == ErrorCode::InvalidState, "Inject while Live rejected");
        Result<void> liveInit = app->Initialize();
        CHECK(!liveInit && liveInit.Code() == ErrorCode::InvalidState, "double Initialize while Live rejected");

        // Non-finite Tick rejected; negative Tick clamped to 0
        const double nanVal = std::numeric_limits<double>::quiet_NaN();
        const double posInf = std::numeric_limits<double>::infinity();
        const double negInf = -posInf;
        CHECK(!app->Tick(nanVal) && app->Tick(nanVal).Code() == ErrorCode::InvalidArgument, "Tick(NaN) rejected");
        CHECK(!app->Tick(posInf) && app->Tick(posInf).Code() == ErrorCode::InvalidArgument, "Tick(+Inf) rejected");
        CHECK(!app->Tick(negInf) && app->Tick(negInf).Code() == ErrorCode::InvalidArgument, "Tick(-Inf) rejected");
        CHECK(app->Tick(-1.5).IsOk() && app->CurrentTick() == 0, "Tick(-1.5) clamped cleanly");

        app->Shutdown();
        CHECK(app->Stopped(), "bad-desc Shutdown");
        h.MixU64(static_cast<uint64_t>(dupRes.Code()));
        ++outCases;
    }

    // 2F. Missing host services (each of the 5 required fields nulled) + invalid EngineConfig values
    {
        // No Inject at all
        {
            Unique<EngineApp> uninjected = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{});
            CHECK(static_cast<bool>(uninjected), "uninjected MakeUnique");
            Result<void> rNoHost = uninjected->Initialize();
            CHECK(!rNoHost && rNoHost.Code() == ErrorCode::MissingDependency, "Initialize without Inject rejected");
        }

        for (unsigned field = 0; field < 5; ++field) {
            pal::PlatformHostServices bad = hs;
            if (field == 0) {
                bad.clock = nullptr;
            } else if (field == 1) {
                bad.memory = nullptr;
            } else if (field == 2) {
                bad.vfs = nullptr;
            } else if (field == 3) {
                bad.io = nullptr;
            } else {
                bad.lifecycle = nullptr;
            }
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{});
            CHECK(static_cast<bool>(app), "partial host MakeUnique");
            Result<void> inj = app->Inject(bad);
            CHECK(!inj && inj.Code() == ErrorCode::MissingDependency, "partial host Inject rejected");
            Result<void> ini = app->Initialize();
            CHECK(!ini && ini.Code() == ErrorCode::MissingDependency, "partial host Initialize rejected");
            h.MixU64(field + 1u);
        }

        const double nanVal = std::numeric_limits<double>::quiet_NaN();
        const double infVal = std::numeric_limits<double>::infinity();
        const EngineConfig badConfigs[] = {
            {.fixedDeltaSeconds = 0.0},
            {.fixedDeltaSeconds = -0.01},
            {.fixedDeltaSeconds = 1.5},
            {.fixedDeltaSeconds = nanVal},
            {.fixedDeltaSeconds = infVal},
            {.maxFrameDelta = 0.0},
            {.maxFrameDelta = -1.0},
            {.maxFrameDelta = 3601.0},
            {.maxFrameDelta = nanVal},
            {.maxSubSteps = 0},
        };
        for (size_t i = 0; i < sizeof(badConfigs) / sizeof(badConfigs[0]); ++i) {
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), badConfigs[i]);
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "bad-config Inject");
            uint32_t builds = 0;
            CHECK(app->AddPlugin(OwnPlugin<MinimalPlugin>(alloc, "CfgMod", Span<const StringView>{}, &builds)).IsOk(),
                  "bad-config AddPlugin");
            Result<void> ini = app->Initialize();
            CHECK(!ini && ini.Code() == ErrorCode::InvalidArgument && builds == 0, "bad EngineConfig rejected");
            h.MixU64(static_cast<uint64_t>(i) + 100u);
        }
        ++outCases;
    }

    // 2G. Round 6/7 jobs::Compile dependency validation, clean cycle diagnostics, and Plan query/SelectFirstError helpers
    {
        // Invalid `after` dependency names (empty, embedded NUL, invalid UTF-8) rejected with InvalidArgument & clean diagnostic.
        const char nulDep[4] = {'A', '\0', 'B', 'C'};
        const char badUtf8Dep[3] = {static_cast<char>(0xFF), static_cast<char>(0xFE), 'Z'};
        const StringView badDeps[3] = {StringView(""), StringView(nulDep, 4), StringView(badUtf8Dep, 3)};
        for (unsigned d = 0; d < 3; ++d) {
            const StringView afterArr[1] = {badDeps[d]};
            const jobs::System syss[2] = {
                {"Root", 1u, Stage::FixedUpdate, 0u, {}, {}},
                {"BadDepNode", 2u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(afterArr, 1)},
            };
            jobs::Chain diag{};
            Result<jobs::Plan> res = jobs::Compile(Span<const jobs::System>(syss, 2), diag, false);
            CHECK(!res && res.Code() == ErrorCode::InvalidArgument && res.GetError().position == 1u,
                  "2G invalid after dependency rejected with exact node index");
            CHECK(diag.size == 1u && diag.names[0] == "BadDepNode" && diag.names[1].IsEmpty(),
                  "2G invalid after diagnostic names consumer only");
            h.MixU64(0x2600u + d);
        }

        // Out-of-range Stage rejected with InvalidArgument; cross-stage & cross-barrier rejected with InvalidState.
        {
            const jobs::System badStage[1] = {{"BadStageSys", 1u, static_cast<Stage>(7), 0u, {}, {}}};
            jobs::Chain diag{};
            Result<jobs::Plan> res = jobs::Compile(Span<const jobs::System>(badStage, 1), diag, false);
            CHECK(!res && res.Code() == ErrorCode::InvalidArgument && diag.size == 1u &&
                      diag.names[0] == "BadStageSys",
                  "2G out-of-range Stage rejected");

            const StringView afterA[1] = {"A"};
            const jobs::System crossStage[2] = {
                {"A", 1u, Stage::First, 0u, {}, {}},
                {"B", 2u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(afterA, 1)},
            };
            Result<jobs::Plan> csRes = jobs::Compile(Span<const jobs::System>(crossStage, 2), diag, false);
            CHECK(!csRes && csRes.Code() == ErrorCode::InvalidState && diag.size == 2u && diag.names[0] == "B" &&
                      diag.names[1] == "A",
                  "2G cross-stage dependency rejected with InvalidState");

            const jobs::System crossBarrier[2] = {
                {"A", 1u, Stage::FixedUpdate, 0u, {}, {}},
                {"B", 2u, Stage::FixedUpdate, 1u, {}, Span<const StringView>(afterA, 1)},
            };
            Result<jobs::Plan> cbRes = jobs::Compile(Span<const jobs::System>(crossBarrier, 2), diag, false);
            CHECK(!cbRes && cbRes.Code() == ErrorCode::InvalidState && diag.size == 2u && diag.names[0] == "B" &&
                      diag.names[1] == "A",
                  "2G cross-barrier dependency rejected with InvalidState");
        }

        // Cycle trace cleanliness (no stale entries past diag.size) & CPU stableId-deterministic cycle reporting.
        {
            const StringView dTail[1] = {"CyA"};
            const StringView dCyA[1] = {"CyB"};
            const StringView dCyB[1] = {"CyA"};
            const jobs::System order1[3] = {
                {"Tail", 99u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(dTail, 1)},
                {"CyA", 10u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(dCyA, 1)},
                {"CyB", 20u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(dCyB, 1)},
            };
            const jobs::System order2[3] = {order1[2], order1[0], order1[1]};
            jobs::Chain diag1{};
            jobs::Chain diag2{};
            Result<jobs::Plan> r1 = jobs::Compile(Span<const jobs::System>(order1, 3), diag1, false);
            Result<jobs::Plan> r2 = jobs::Compile(Span<const jobs::System>(order2, 3), diag2, false);
            CHECK(!r1 && r1.Code() == ErrorCode::CyclicDependency && !r2 && r2.Code() == ErrorCode::CyclicDependency,
                  "2G CPU cycle rejected in both registration orders");
            CHECK(diag1.size == 3u && diag2.size == 3u, "2G CPU cycle diagnostic exact size 3");
            for (unsigned i = 0; i < diag1.size; ++i) {
                CHECK(diag1.names[i] == diag2.names[i], "2G CPU cycle diagnostic invariant to registration order");
            }
            for (unsigned i = diag1.size; i < diag1.names.Size(); ++i) {
                CHECK(diag1.names[i].IsEmpty() && diag2.names[i].IsEmpty(),
                      "2G cycle diagnostic leaves zero stale names past diag.size");
            }
        }

        // Plan::DependsOn, OrderPosition, and SelectFirstError (canonicalOrder=false vs true + fail-closed invalid plan/span).
        {
            const StringView afterS0[1] = {"S0"};
            // Node 0 ("S1") depends on Node 1 ("S0"): topological order is [1, 0].
            const jobs::System syss[2] = {
                {"S1", 200u, Stage::FixedUpdate, 0u, {}, Span<const StringView>(afterS0, 1)},
                {"S0", 100u, Stage::FixedUpdate, 0u, {}, {}},
            };
            jobs::Chain diag{};
            Result<jobs::Plan> compiled = jobs::Compile(Span<const jobs::System>(syss, 2), diag, false);
            CHECK(compiled.IsOk() && compiled.Value().Valid(), "2G Plan compile valid");
            const jobs::Plan& plan = compiled.Value();
            CHECK(plan.DependsOn(0u, 1u) && !plan.DependsOn(1u, 0u) && !plan.DependsOn(0u, 0u) &&
                      !plan.DependsOn(2u, 0u) && !plan.DependsOn(0u, 99u),
                  "2G Plan::DependsOn exact and bounds-checked");
            CHECK(plan.OrderPosition(1u) == 0u && plan.OrderPosition(0u) == 1u &&
                      plan.OrderPosition(2u) == jobs::kMaxNodes && plan.OrderPosition(99u) == jobs::kMaxNodes,
                  "2G Plan::OrderPosition exact and bounds-checked");

            const Error okErrs[2] = {{}, {}};
            CHECK(plan.SelectFirstError(Span<const Error>(okErrs, 2), false).IsOk() &&
                      plan.SelectFirstError(Span<const Error>(okErrs, 2), true).IsOk(),
                  "2G SelectFirstError all-Ok returns Ok");

            const Error bothErrs[2] = {
                Error{ErrorCode::IOError, "Test", "node0-err", 0u},
                Error{ErrorCode::NotFound, "Test", "node1-err", 77u},
            };
            // Index order selects node 0 (fills position=0); canonical order selects node 1 (preserves position=77)!
            const Error firstByIdx = plan.SelectFirstError(Span<const Error>(bothErrs, 2), false);
            const Error firstByCanon = plan.SelectFirstError(Span<const Error>(bothErrs, 2), true);
            CHECK(firstByIdx.code == ErrorCode::IOError && firstByIdx.position == 0u,
                  "2G SelectFirstError index-order picks node 0");
            CHECK(firstByCanon.code == ErrorCode::NotFound && firstByCanon.position == 77u,
                  "2G SelectFirstError canonical-order picks topo-first node 1 and preserves non-zero position");

            // Non-zero node index fills position when error.position == 0.
            const Error node1ZeroPos[2] = {{}, Error{ErrorCode::OutOfCapacity, "Test", "n1", 0u}};
            const Error filled = plan.SelectFirstError(Span<const Error>(node1ZeroPos, 2), true);
            CHECK(filled.code == ErrorCode::OutOfCapacity && filled.position == 1u,
                  "2G SelectFirstError fills node index when error.position == 0");

            // Fail-closed on too-small error span and invalid Plan.
            const Error shortSpan = plan.SelectFirstError(Span<const Error>(bothErrs, 1), false);
            CHECK(shortSpan.code == ErrorCode::InvalidArgument, "2G SelectFirstError rejects short span");
            jobs::Plan invalidPlan{};
            invalidPlan.count = jobs::kMaxNodes + 1u;
            const Error invErr = invalidPlan.SelectFirstError(Span<const Error>(bothErrs, 2), false);
            CHECK(invErr.code == ErrorCode::InvalidState, "2G SelectFirstError fails closed on invalid Plan");
            h.MixU64(static_cast<uint64_t>(firstByCanon.position) ^ static_cast<uint64_t>(filled.position));
        }

        // FixedPhase barrier validation: duplicate StructuralCommit -> AlreadyExists; missing prerequisite -> MissingDependency.
        {
            class BadBarrierPlugin final : public IPlugin {
            public:
                explicit BadBarrierPlugin(bool dupCommit) noexcept : m_dup(dupCommit) {}
                StringView Name() const override { return "BadBarrier"; }
                Result<void> Build(PluginContext& ctx) override {
                    if (m_dup) {
                        Result<void> r = ctx.RegisterFixedSystem(FixedPhase::StructuralCommit, "SC1",
                                                                 {[](void*, float) {}, nullptr});
                        if (!r) {
                            return r;
                        }
                        return ctx.RegisterFixedSystem(FixedPhase::StructuralCommit, "SC2",
                                                       {[](void*, float) {}, nullptr});
                    }
                    // Register Hierarchy without StructuralCommit prerequisite!
                    return ctx.RegisterFixedSystem(FixedPhase::Hierarchy, "HierNoPre", {[](void*, float) {}, nullptr});
                }

            private:
                bool m_dup = false;
            };
            const uint64_t allocBefore = alloc.ActiveCount();
            {
                Unique<EngineApp> a1 = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                CHECK(static_cast<bool>(a1) && a1->Inject(hs).IsOk(), "2G dup barrier setup");
                CHECK(a1->AddPlugin(OwnPlugin<BadBarrierPlugin>(alloc, true)).IsOk(), "2G dup barrier plugin");
                Result<void> r1 = a1->Initialize();
                CHECK(!r1 && r1.Code() == ErrorCode::AlreadyExists && a1->Stopped() && a1->Effects() == 0,
                      "2G duplicate StructuralCommit rejected with full unwind");

                Unique<EngineApp> a2 = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                CHECK(static_cast<bool>(a2) && a2->Inject(hs).IsOk(), "2G missing prereq setup");
                CHECK(a2->AddPlugin(OwnPlugin<BadBarrierPlugin>(alloc, false)).IsOk(), "2G missing prereq plugin");
                Result<void> r2 = a2->Initialize();
                CHECK(!r2 && r2.Code() == ErrorCode::MissingDependency && a2->Stopped() && a2->Effects() == 0,
                      "2G missing FixedPhase prerequisite rejected with full unwind");
            }
            CHECK(alloc.ActiveCount() == allocBefore, "2G barrier rejection zero leaks");
        }
        ++outCases;
    }

    outHash = h.value;
    return true;
}

// ============================================================================
// Suite 3: MID_INIT_ROLLBACK (8-node DAG, every node k=0..7 x all fault modes)
// ============================================================================
void BuildEightNodeSpecs(NodeSpec (&specs)[8]) {
    // 0 -> {1, 2} -> 3 -> {4, 5}, 4 -> 6, {5, 6} -> 7
    specs[0] = {"P0", 0, {}, {}, 0, {1, 2}, 2, Stage::First, 10, 96, 48, true, true, true};
    specs[1] = {"P1", 1, {0}, {"P0"}, 1, {3}, 1, Stage::FixedUpdate, 10, 96, 48, true, true, true};
    specs[2] = {"P2", 2, {0}, {"P0"}, 1, {3}, 1, Stage::FixedUpdate, 20, 96, 48, true, true, true};
    specs[3] = {"P3", 3, {1, 2}, {"P1", "P2"}, 2, {4, 5}, 2, Stage::Update, 10, 96, 48, true, true, true};
    specs[4] = {"P4", 4, {3}, {"P3"}, 1, {6}, 1, Stage::PostUpdate, 10, 96, 48, true, true, true};
    specs[5] = {"P5", 5, {3}, {"P3"}, 1, {7}, 1, Stage::PostUpdate, 20, 96, 48, true, true, true};
    specs[6] = {"P6", 6, {4}, {"P4"}, 1, {7}, 1, Stage::Extract, 10, 96, 48, true, true, true};
    specs[7] = {"P7", 7, {5, 6}, {"P5", "P6"}, 2, {}, 0, Stage::Last, 10, 96, 48, true, true, true};
}

bool RunSuiteMidInitRollback(TrackedAllocator& alloc, StringName pulseEvent, uint64_t& outHash, uint32_t& outCases) {
    Hasher h;
    outCases = 0;

    NodeSpec specs[8]{};
    BuildEightNodeSpecs(specs);

    // 3A. Every node k = 0..7 x 7 fault modes (PreEffect, AfterService/MidEffect, AfterStage, AfterEvent, PostEffect,
    //     CancelStartup, ExhaustScope)
    const FaultMode modes[7] = {
        FaultMode::FailPreEffect, FaultMode::FailMidEffect, FaultMode::FailAfterStage, FaultMode::FailAfterEvent,
        FaultMode::FailPostEffect, FaultMode::CancelStartup, FaultMode::ExhaustScope,
    };
    const ErrorCode expectedCodes[7] = {
        ErrorCode::InternalError, ErrorCode::InternalError, ErrorCode::InternalError, ErrorCode::InternalError,
        ErrorCode::InternalError, ErrorCode::Canceled,      ErrorCode::OutOfCapacity,
    };

    for (unsigned failNode = 0; failNode < 8; ++failNode) {
        for (unsigned m = 0; m < 7; ++m) {
            const uint64_t baseAllocs = alloc.ActiveCount();
            const uint64_t baseBytes = alloc.ActiveBytes();
            {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &alloc;
                ServiceBank bank;
                LifecycleTrace trace;
                FaultControl faults;
                faults.Reset();
                faults.mode[failNode] = modes[m];

                Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "rollback setup");
                // Add in scrambled deterministic order (reverse) so topological sort is also active
                for (int i = 7; i >= 0; --i) {
                    CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, specs[i], pulseEvent, alloc, bank, trace, &faults))
                              .IsOk(),
                          "rollback AddPlugin");
                }
                const uint64_t appBaselineAllocs = alloc.ActiveCount();
                const uint64_t appBaselineBytes = alloc.ActiveBytes();

                Result<void> failRes = app->Initialize();
                CHECK(!failRes && failRes.Code() == expectedCodes[m], "rollback returned expected ErrorCode");
                CHECK(app->Stopped() && !app->Published(), "rollback returned app to Idle");
                CHECK(app->Services() == 0 && app->Effects() == 0, "rollback cleared all services & effects");
                CHECK(trace.livePayloads == 0, "rollback freed all plugin payload buffers");
                CHECK(!trace.serviceVisibilityError, "rollback maintained service visibility invariants");
                CHECK(alloc.ActiveCount() == appBaselineAllocs && alloc.ActiveBytes() == appBaselineBytes,
                      "rollback left 0 leaked bytes on EngineApp");

                // Find index of failNode in trace.buildOrder:
                CHECK(trace.buildOrderLen > 0 && trace.buildOrder[trace.buildOrderLen - 1] == failNode,
                      "failing node was last Build called");
                const unsigned builtBeforeFail = trace.buildOrderLen - 1;
                CHECK(trace.shutdownCount[failNode] == 0, "failing node must NOT receive Shutdown()");
                CHECK(trace.shutdownOrderLen == builtBeforeFail, "exact count of prior built nodes received Shutdown");
                for (unsigned k = 0; k < builtBeforeFail; ++k) {
                    const uint32_t expectedNode = trace.buildOrder[builtBeforeFail - 1u - k];
                    CHECK(trace.shutdownOrder[k] == expectedNode, "rollback unwind exact reverse order");
                    CHECK(trace.shutdownCount[expectedNode] == 1, "prior node Shutdown called once");
                }
                // Nodes after failNode were never built or shut down:
                unsigned totalBuilt = 0;
                for (unsigned n = 0; n < 8; ++n) {
                    totalBuilt += trace.buildCount[n];
                }
                CHECK(totalBuilt == trace.buildOrderLen, "no nodes built after failing node");

                // Verify failing node's own partial cleanups ran BEFORE any prior node's Shutdown!
                size_t firstShutdownPos = trace.count;
                for (size_t r = 0; r < trace.count; ++r) {
                    if (trace.records[r].kind == TraceKind::Shutdown) {
                        firstShutdownPos = r;
                        break;
                    }
                }
                for (size_t r = 0; r < trace.count; ++r) {
                    if (trace.records[r].kind == TraceKind::Cleanup && trace.records[r].nodeId == failNode) {
                        CHECK(r < firstShutdownPos, "failing node EffectScope disposed BEFORE prior node Shutdown");
                    }
                }

                // Post-rollback Emit & StepFixedTicks must NOT invoke any stale callbacks!
                const size_t traceLenAfterFail = trace.count;
                app->Emit(pulseEvent);
                Result<void> staleStep = app->StepFixedTicks(1);
                CHECK(!staleStep && staleStep.Code() == ErrorCode::InvalidState, "StepFixedTicks rejected after rollback");
                CHECK(trace.count == traceLenAfterFail, "no stale event/stage callbacks invoked after rollback");

                trace.HashInto(h);

                // Immediate same-app retry after clearing fault MUST succeed cleanly!
                faults.Reset();
                trace.ClearRun();
                CHECK(app->Initialize().IsOk() && app->Published(), "same-app retry Initialize succeeds");
                CHECK(app->Services() == 8 && trace.buildOrderLen == 8 && !trace.serviceVisibilityError,
                      "retry built all 8 plugins cleanly");
                app->Emit(pulseEvent);
                CHECK(app->StepFixedTicks(1).IsOk(), "retry StepFixedTicks succeeds");
                app->Shutdown();
                CHECK(app->Stopped() && app->Services() == 0 && app->Effects() == 0 && trace.livePayloads == 0,
                      "retry Shutdown clean");
                CHECK(trace.shutdownOrderLen == 8 && !trace.serviceVisibilityError, "retry 8 shutdowns clean");
                for (unsigned k = 0; k < 8; ++k) {
                    CHECK(trace.shutdownOrder[k] == trace.buildOrder[7u - k], "retry exact reverse teardown");
                }
                CHECK(alloc.ActiveCount() == appBaselineAllocs && alloc.ActiveBytes() == appBaselineBytes,
                      "retry returned to exact app baseline");
                trace.HashInto(h);
            }
            CHECK(alloc.ActiveCount() == baseAllocs && alloc.ActiveBytes() == baseBytes, "rollback case 0 leaks");
            ++outCases;
        }
    }

    // 3B. Deterministic OOM sweep across EVERY single allocation during Initialize()!
    // Each of the 8 plugins does 3 tracked allocations (payload1, stage String name, payload2) = 24 allocs,
    // PLUS host-injected ServiceRegistry map allocations (initial + rehash),
    // PLUS 1 allocation in m_jobs.Start() for JobSystem::Pool!
    // Sweeping failAfter = 0..31 hits EVERY plugin, ServiceRegistry, AND post-all-built JobSystem::Start failure!
    {
        bool hitPostBuildPoolOom = false;
        for (uint32_t failAfter = 0; failAfter < 32; ++failAfter) {
            const uint64_t baseAllocs = alloc.ActiveCount();
            {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &alloc;
                ServiceBank bank;
                LifecycleTrace trace;

                Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "oom sweep setup");
                for (unsigned i = 0; i < 8; ++i) {
                    CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, specs[i], pulseEvent, alloc, bank, trace, nullptr))
                              .IsOk(),
                          "oom sweep AddPlugin");
                }
                const uint64_t appBaseAllocs = alloc.ActiveCount();
                const uint64_t appBaseBytes = alloc.ActiveBytes();

                alloc.ResetArmTrigger();
                alloc.ArmFailAfter(failAfter);
                Result<void> res = app->Initialize();
                alloc.DisarmFail();

                if (alloc.FailWasTriggered()) {
                    CHECK(!res && res.Code() == ErrorCode::OutOfMemory, "injected OOM returned OutOfMemory");
                    CHECK(app->Stopped() && !app->Published(), "OOM returned app to Idle");
                    CHECK(app->Services() == 0 && app->Effects() == 0 && trace.livePayloads == 0,
                          "OOM rolled back all services/effects/payloads");
                    CHECK(alloc.ActiveCount() == appBaseAllocs && alloc.ActiveBytes() == appBaseBytes,
                          "OOM left 0 leaked allocations");
                    if (trace.buildOrderLen == 0) {
                        // Pre-build RuntimeTables OOM before plugin 0 Build() ran
                        CHECK(trace.shutdownOrderLen == 0, "pre-build OOM ran 0 shutdowns");
                    } else if (trace.buildOrderLen == 8 && trace.shutdownOrderLen == 8) {
                        // This was the m_jobs.Start() Pool OOM after all 8 plugins built!
                        hitPostBuildPoolOom = true;
                        for (unsigned k = 0; k < 8; ++k) {
                            CHECK(trace.shutdownOrder[k] == trace.buildOrder[7u - k],
                                  "post-build JobSystem::Start OOM unwound all 8 in exact reverse order");
                        }
                    } else {
                        CHECK(trace.shutdownOrderLen == trace.buildOrderLen - 1,
                              "mid-build OOM unwound exact prior built plugins");
                    }
                    // Retry after disarming OOM must succeed cleanly!
                    trace.ClearRun();
                    CHECK(app->Initialize().IsOk() && app->Published(), "retry after OOM succeeds");
                    app->Shutdown();
                    CHECK(app->Stopped() && trace.livePayloads == 0, "retry after OOM Shutdown clean");
                    CHECK(alloc.ActiveCount() == appBaseAllocs && alloc.ActiveBytes() == appBaseBytes,
                          "retry after OOM 0 leaks");
                    h.MixU64(failAfter + 1u);
                    h.MixU64(trace.shutdownOrderLen);
                    ++outCases;
                } else {
                    // Beyond total allocation count of Initialize() -> succeeded cleanly
                    CHECK(res.IsOk() && app->Published(), "Initialize succeeded beyond OOM count");
                    app->Shutdown();
                    break;
                }
            }
            CHECK(alloc.ActiveCount() == baseAllocs, "oom sweep cycle 0 leaks");
        }
        CHECK(hitPostBuildPoolOom, "OOM sweep must have covered post-build JobSystem::Start rollback");
    }

    outHash = h.value;
    return true;
}

// ============================================================================
// Suite 4: CONTRACT_GUARDS (ServiceRegistry gen, EffectScope re-entrancy,
//          7-Stage order/headless/Tick/Pause, 64-cap, Token & Drain Gate)
// ============================================================================
bool RunSuiteContractGuards(TrackedAllocator& alloc, StringName pulseEvent, uint64_t& outHash, uint32_t& outCases) {
    Hasher h;
    outCases = 0;

    // 4A. ServiceRegistry generation guard, host-injected allocator + OOM safety, standalone fallback, Lock/Unlock
    {
        // 4A.1 Host-injected allocator path (zero private HeapAllocator; tracked & OOM-safe)
        {
            const uint64_t baseAllocs = alloc.ActiveCount();
            const uint64_t totalBefore = alloc.TotalAllocs();
            {
                ServiceRegistry reg(alloc.Context());
                CHECK(reg.HasInjectedAllocator(), "injected ServiceRegistry reports HasInjectedAllocator");
                struct SvcOne {
                    int v = 1;
                };
                struct SvcTwo {
                    int v = 2;
                };
                SvcOne s1a{11}, s1b{22};
                SvcTwo s2{33};

                EffectScope scopeA(4);
                EffectScope scopeB(4);
                EffectScope fullScope(1);

                // Injected OOM on initial ServiceRegistry allocation returns OutOfMemory cleanly
                alloc.ResetArmTrigger();
                alloc.ArmFailAfter(0);
                Result<void> oomReg = reg.Register(&s1a, scopeA);
                alloc.DisarmFail();
                CHECK(!oomReg && oomReg.Code() == ErrorCode::OutOfMemory && alloc.FailWasTriggered() &&
                          reg.Count() == 0 && scopeA.TrackedCount() == 0,
                      "ServiceRegistry uses injected allocator and handles OOM cleanly");

                // Null pointer rejected
                Result<void> nullReg = reg.Register<SvcOne>(nullptr, scopeA);
                CHECK(!nullReg && nullReg.Code() == ErrorCode::InvalidArgument && reg.Count() == 0,
                      "null service rejected");

                // Register s1a into scopeA (allocates via injected alloc)
                CHECK(reg.Register(&s1a, scopeA).IsOk() && reg.Find<SvcOne>() == &s1a && reg.Count() == 1,
                      "register s1a");
                CHECK(alloc.TotalAllocs() > totalBefore, "ServiceRegistry allocated from injected host allocator");

                // SetAllocator rejected while services are bound
                CHECK(!reg.SetAllocator(alloc.Context()), "SetAllocator rejected while non-empty");

                // Duplicate rejected without touching scopeB or existing binding
                Result<void> dupReg = reg.Register(&s1b, scopeB);
                CHECK(!dupReg && dupReg.Code() == ErrorCode::AlreadyExists && reg.Find<SvcOne>() == &s1a &&
                          scopeB.TrackedCount() == 0,
                      "duplicate service rejected cleanly");

                // Erase s1a, re-register s1b in scopeB (new generation!), then dispose scopeA -> s1b MUST survive!
                CHECK(reg.Erase<SvcOne>() && reg.Count() == 0, "erase s1a");
                CHECK(reg.Register(&s1b, scopeB).IsOk() && reg.Find<SvcOne>() == &s1b, "re-register s1b new gen");
                scopeA.DisposeAll();
                CHECK(reg.Find<SvcOne>() == &s1b && reg.Count() == 1, "stale generation scopeA must NOT remove s1b");

                // Full EffectScope rejects registration transactionally (service NOT inserted!)
                uint32_t dummyCalled = 0;
                CHECK(fullScope.Track({[](void* c) { ++(*static_cast<uint32_t*>(c)); }, &dummyCalled}).IsOk(),
                      "fill fullScope");
                Result<void> fullReg = reg.Register(&s2, fullScope);
                CHECK(!fullReg && fullReg.Code() == ErrorCode::OutOfCapacity, "full scope rejects Register");
                CHECK(reg.Find<SvcTwo>() == nullptr && reg.Count() == 1,
                      "failed Register leaves ServiceRegistry untouched");
                fullScope.DisposeAll();
                CHECK(dummyCalled == 1, "fullScope cleanup still ran");

                // LockForRuntime blocks Find, Register, Erase
                reg.LockForRuntime();
                CHECK(reg.Find<SvcOne>() == nullptr, "locked Find returns nullptr");
                CHECK(!reg.Erase<SvcOne>(), "locked Erase returns false");
                Result<void> lockedReg = reg.Register(&s2, scopeB);
                CHECK(!lockedReg && lockedReg.Code() == ErrorCode::InvalidState, "locked Register rejected");
                reg.UnlockForShutdown();
                CHECK(reg.Find<SvcOne>() == &s1b, "unlocked Find restored");

                scopeB.DisposeAll();
                CHECK(reg.Count() == 0 && reg.Find<SvcOne>() == nullptr, "scopeB removed s1b");
                reg.Release();
                CHECK(alloc.ActiveCount() == baseAllocs, "ServiceRegistry::Release frees table back to host allocator");
            }
            CHECK(alloc.ActiveCount() == baseAllocs, "injected ServiceRegistry 0 leaks");
        }
        // 4A.2 Default-constructed standalone ServiceRegistry (bounded inline fallback, zero heap allocs)
        {
            const uint64_t totalBefore = alloc.TotalAllocs();
            ServiceRegistry standalone;
            CHECK(!standalone.HasInjectedAllocator(), "default ServiceRegistry uses inline fallback");
            EffectScope sA(4);
            EffectScope sB(4);
            int v1 = 10, v2 = 20;
            CHECK(standalone.Register(&v1, sA).IsOk() && standalone.Find<int>() == &v1 && standalone.Count() == 1,
                  "standalone register v1");
            CHECK(standalone.Erase<int>() && standalone.Register(&v2, sB).IsOk(), "standalone re-register v2");
            sA.DisposeAll();
            CHECK(standalone.Find<int>() == &v2 && standalone.Count() == 1, "standalone stale gen guard");
            sB.DisposeAll();
            CHECK(standalone.Count() == 0 && alloc.TotalAllocs() == totalBefore, "standalone zero heap allocs");
        }
        h.MixU64(0x4A01u);
        ++outCases;
    }

    // 4B. EffectScope re-entrant DisposeAll & Track-during-DisposeAll guard & null callback rejection
    {
        EffectScope scope(8);
        CHECK(!scope.Track({}) && scope.Track({}).Code() == ErrorCode::InvalidArgument, "null cleanup rejected");

        struct ReentrantCtx {
            EffectScope* scope = nullptr;
            uint32_t log[8]{};
            unsigned count = 0;
            bool trackFailedDuringDispose = false;
        } rctx{&scope};

        CHECK(scope.Track({[](void* c) {
                               auto* r = static_cast<ReentrantCtx*>(c);
                               r->log[r->count++] = 1;
                           },
                           &rctx})
                  .IsOk(),
              "track 1");
        CHECK(scope.Track({[](void* c) {
                               auto* r = static_cast<ReentrantCtx*>(c);
                               r->log[r->count++] = 2;
                               // Re-entrant DisposeAll must be a safe no-op!
                               r->scope->DisposeAll();
                               // Track during DisposeAll must fail OutOfCapacity!
                               Result<void> tr = r->scope->Track({[](void*) {}, nullptr});
                               r->trackFailedDuringDispose = (!tr && tr.Code() == ErrorCode::OutOfCapacity);
                           },
                           &rctx})
                  .IsOk(),
              "track 2");
        CHECK(scope.Track({[](void* c) {
                               auto* r = static_cast<ReentrantCtx*>(c);
                               r->log[r->count++] = 3;
                           },
                           &rctx})
                  .IsOk(),
              "track 3");

        scope.DisposeAll();
        CHECK(rctx.count == 3 && rctx.log[0] == 3 && rctx.log[1] == 2 && rctx.log[2] == 1,
              "re-entrant DisposeAll ran exact LIFO 3,2,1 once");
        CHECK(rctx.trackFailedDuringDispose, "Track during DisposeAll rejected");
        CHECK(scope.TrackedCount() == 0, "scope empty after DisposeAll");
        // Idempotent second DisposeAll
        scope.DisposeAll();
        CHECK(rctx.count == 3, "second DisposeAll is no-op");
        h.MixU64(0x4B02u);
        ++outCases;
    }

    // 4C. 7-Stage ordering, tie-breaking, headless filtering, Tick accumulator/backlog/pause
    {
        struct StageLog {
            uint32_t seq[128]{};
            unsigned count = 0;
            void Push(uint32_t id) noexcept {
                if (count < 128) {
                    seq[count++] = id;
                }
            }
        };
        struct StageBind {
            StageLog* log = nullptr;
            uint32_t id = 0;
        };
        class SevenStagePlugin final : public IPlugin {
        public:
            explicit SevenStagePlugin(StageLog& log) noexcept : m_log(log) {}
            StringView Name() const override {
                return "SevenStage";
            }
            Result<void> Build(PluginContext& ctx) override {
                // Register in scrambled stage & order values, including negative orders and ties!
                struct Item {
                    Stage stage;
                    const char* name;
                    int32_t order;
                    uint32_t tag;
                };
                const Item items[11] = {
                    {Stage::Last, "L_pos", 10, 72},
                    {Stage::Render, "R_zero", 0, 61},
                    {Stage::FixedUpdate, "FX_tie2", 5, 23},
                    {Stage::First, "F_neg", -5, 11},
                    {Stage::Extract, "E_zero", 0, 51},
                    {Stage::FixedUpdate, "FX_neg", -10, 21},
                    {Stage::PostUpdate, "PU_zero", 0, 41},
                    {Stage::Update, "U_zero", 0, 31},
                    {Stage::FixedUpdate, "FX_tie1", 5, 22},
                    {Stage::Last, "L_neg", -1, 71},
                    {Stage::First, "F_pos", 2, 12},
                };
                // Also verify invalid stage & invalid args are rejected cleanly without side effects
                Result<void> badStage = ctx.RegisterStageSystem(static_cast<Stage>(7), "Bad", {[](void*, float) {}, nullptr});
                if (badStage || badStage.Code() != ErrorCode::InvalidArgument) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected bad stage rejection"};
                }
                Result<void> badNull = ctx.RegisterStageSystem(Stage::First, "NullCb", {});
                if (badNull || badNull.Code() != ErrorCode::InvalidArgument) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected null stage cb rejection"};
                }
                Result<void> badName = ctx.RegisterStageSystem(Stage::First, "", {[](void*, float) {}, nullptr});
                if (badName || badName.Code() != ErrorCode::InvalidArgument) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected empty stage name rejection"};
                }
                Result<void> badEvt = ctx.SubscribeControlEvent({}, {[](void*, Span<const uint8_t>) {}, nullptr});
                if (badEvt || badEvt.Code() != ErrorCode::InvalidArgument) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected invalid StringName rejection"};
                }

                for (unsigned i = 0; i < 11; ++i) {
                    m_binds[i] = {&m_log, items[i].tag};
                    Result<void> r = ctx.RegisterStageSystem(
                        items[i].stage, items[i].name,
                        Callback<void(float)>{
                            [](void* c, float) {
                                auto* b = static_cast<StageBind*>(c);
                                b->log->Push(b->id);
                            },
                            &m_binds[i]},
                        items[i].order);
                    if (!r) {
                        return r;
                    }
                }
                return {};
            }

        private:
            StageLog& m_log;
            StageBind m_binds[11]{};
        };

        class BarrierPlugin final : public IPlugin {
        public:
            explicit BarrierPlugin(StageLog& log) : m_log(log) {}
            StringView Name() const override {
                return "FixedBarriers";
            }
            Result<void> Build(PluginContext& ctx) override {
                const unsigned attempt = m_attempt++;
                auto callback = [](void* c, float) {
                    auto* b = static_cast<StageBind*>(c);
                    b->log->Push(b->id);
                };
                // Reverse registration, and make every later phase numerically earlier.
                for (unsigned i = 8; i > 0; --i) {
                    if (attempt < 4 && i == 4 + attempt) {
                        continue; // Omit commit, hierarchy, gather, simulate in turn.
                    }
                    m_entries[i] = {&m_log, i};
                    Callback<void(float)> cb{callback, &m_entries[i]};
                    Result<void> status = i == 1
                        ? ctx.RegisterStageSystem(Stage::FixedUpdate, "Legacy", std::move(cb), INT32_MAX)
                        : ctx.RegisterFixedSystem(static_cast<FixedPhase>(i - 1), "Fixed", std::move(cb),
                                                  INT32_MIN + static_cast<int32_t>(8 - i));
                    if (!status) {
                        return status;
                    }
                }
                if (attempt == 4) {
                    return ctx.RegisterFixedSystem(FixedPhase::StructuralCommit, "Duplicate", {callback, &m_entries[4]});
                }
                if (attempt == 5) {
                    return ctx.RegisterFixedSystem(static_cast<FixedPhase>(255), "Invalid", {callback, &m_entries[4]});
                }
                return {};
            }

        private:
            StageLog& m_log;
            StageBind m_entries[9]{};
            unsigned m_attempt = 0;
        };
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            StageLog log;
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context());
            CHECK(app && app->Inject(hs).IsOk(), "fixed barriers host");
            CHECK(app->AddPlugin(OwnPlugin<BarrierPlugin>(alloc, log)).IsOk(), "fixed barriers plugin");
            for (unsigned attempt = 0; attempt < 6; ++attempt) {
                const ErrorCode expected = attempt < 4 ? ErrorCode::MissingDependency
                                          : attempt == 4 ? ErrorCode::AlreadyExists : ErrorCode::InvalidArgument;
                CHECK(app->Initialize().Code() == expected, "reject invalid fixed phase graph");
                CHECK(app->Stopped() && !app->Effects() && !log.count, "barrier rejection unwinds registration");
            }
            CHECK(app->Initialize().IsOk() && app->StepFixedTicks(2).IsOk(), "fixed barriers recover");
            CHECK(log.count == 16, "fixed barrier callback count");
            for (unsigned i = 0; i < 16; ++i) {
                CHECK(log.seq[i] == 1 + i % 8, "fixed barriers override extreme order");
            }
            app->Shutdown();
            CHECK(app->Stopped() && !app->Effects(), "fixed barrier shutdown");
        }

        for (unsigned headlessMode = 0; headlessMode < 2; ++headlessMode) {
            const bool isHeadless = (headlessMode == 1);
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            StageLog slog;
            EngineConfig cfg;
            cfg.fixedDeltaSeconds = 0.05; // 20 Hz for clean exact binary math
            cfg.maxFrameDelta = 0.25;
            cfg.maxSubSteps = 3;
            cfg.headless = isHeadless;

            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "7stage Inject");
            CHECK(app->AddPlugin(OwnPlugin<SevenStagePlugin>(alloc, slog)).IsOk(), "7stage AddPlugin");
            CHECK(app->Initialize().IsOk(), "7stage Initialize");
            CHECK(app->StepFixedTicks(2).IsOk() && app->CurrentTick() == 2, "7stage StepFixedTicks(2)");

            // Expected per fixed tick: First(11,12), FixedUpdate(21,23,22 -> note tie2 registered before tie1!), PostUpdate(41)
            // Then frame tail: Update(31), [Extract(51), Render(61) if !headless], Last(71,72)
            const uint32_t expectedFull[18] = {
                11, 12, 21, 23, 22, 41, // tick 1
                11, 12, 21, 23, 22, 41, // tick 2
                31, 51, 61, 71, 72, 0,
            };
            const uint32_t expectedHeadless[16] = {
                11, 12, 21, 23, 22, 41, // tick 1
                11, 12, 21, 23, 22, 41, // tick 2
                31, 71, 72, 0,
            };
            const unsigned expLen = isHeadless ? 15u : 17u;
            const uint32_t* expArr = isHeadless ? expectedHeadless : expectedFull;
            CHECK(slog.count == expLen, "7stage exact execution length");
            for (unsigned i = 0; i < expLen; ++i) {
                CHECK(slog.seq[i] == expArr[i], "7stage exact stage/order/tie-break sequence");
                h.MixU64(slog.seq[i]);
            }

            // Tick clamping & maxSubSteps backlog dropping: dt = 0.50 -> clamped to 0.25 (drops 0.25),
            // 0.25 / 0.05 = 5 steps -> capped at maxSubSteps=3 (executes 3 ticks, drops remaining 0.10 => total dropped ~0.35)
            CHECK(app->Tick(0.50).IsOk(), "Tick(0.50) clamp+cap");
            CHECK(app->CurrentTick() == 5, "Tick(0.50) executed exactly 3 substeps");
            CHECK(app->DroppedBacklogSeconds() > 0.34 && app->DroppedBacklogSeconds() < 0.36,
                  "DroppedBacklogSeconds accounts for frame clamp + substep cap");

            // Paused host suppresses fixed ticks and resets accumulator.
            // Per Scene §4.2 IsPausedOrJustResumed, the first realtime frame after resume resets the time baseline
            // without burst catch-up or backlog drop, and the subsequent frame resumes fixed stepping.
            const double droppedBeforePause = app->DroppedBacklogSeconds();
            host.NotifyPause(true);
            CHECK(app->Tick(0.20).IsOk() && app->CurrentTick() == 5, "Paused Tick runs 0 fixed ticks");
            host.NotifyPause(false);
            CHECK(app->Tick(0.05).IsOk() && app->CurrentTick() == 5 &&
                      app->DroppedBacklogSeconds() == droppedBeforePause,
                  "First Tick after resume resets time baseline (0 ticks, 0 drop)");
            CHECK(app->Tick(0.05).IsOk() && app->CurrentTick() == 6, "Subsequent unpaused Tick resumes cleanly");

            app->Shutdown();
            CHECK(app->Stopped(), "7stage Shutdown");
        }
        ++outCases;
    }

    // 4D. Stage (256) & ControlEvent (256) global capacity exhaustion (via 4 plugins x 64 = 256, 5th fails on #257)
    {
        class CapFillerPlugin final : public IPlugin {
        public:
            CapFillerPlugin(StringView name, unsigned stagesToAdd, unsigned eventsToAdd, StringName evId,
                            bool expectStageCap, bool expectEventCap, bool* observedOk) noexcept
                : m_name(name),
                  m_stages(stagesToAdd),
                  m_events(eventsToAdd),
                  m_evId(evId),
                  m_expectStageCap(expectStageCap),
                  m_expectEventCap(expectEventCap),
                  m_observedOk(observedOk) {}

            StringView Name() const override {
                return m_name;
            }
            Result<void> Build(PluginContext& ctx) override {
                for (unsigned i = 0; i < m_stages; ++i) {
                    Result<void> r = ctx.RegisterStageSystem(Stage::Update, "S", {[](void*, float) {}, nullptr}, 0);
                    if (!r) {
                        if (m_expectStageCap && i + 1 == m_stages && r.Code() == ErrorCode::OutOfCapacity) {
                            *m_observedOk = true;
                        }
                        return r;
                    }
                }
                for (unsigned i = 0; i < m_events; ++i) {
                    Result<void> r =
                        ctx.SubscribeControlEvent(m_evId, {[](void*, Span<const uint8_t>) {}, nullptr});
                    if (!r) {
                        if (m_expectEventCap && i + 1 == m_events && r.Code() == ErrorCode::OutOfCapacity) {
                            *m_observedOk = true;
                        }
                        return r;
                    }
                }
                return {};
            }

        private:
            StringView m_name;
            unsigned m_stages = 0;
            unsigned m_events = 0;
            StringName m_evId;
            bool m_expectStageCap = false;
            bool m_expectEventCap = false;
            bool* m_observedOk = nullptr;
        };

        // 5 plugins: 4 x 64 = 256 stages, 5th tries 1 stage -> OutOfCapacity, full unwind, 0 leaks!
        {
            const uint64_t baseAllocs = alloc.ActiveCount();
            {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &alloc;
                Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "stage-cap Inject");
                bool observed = false;
                const char* names[5] = {"SF0", "SF1", "SF2", "SF3", "SF4"};
                for (unsigned i = 0; i < 4; ++i) {
                    CHECK(app->AddPlugin(OwnPlugin<CapFillerPlugin>(alloc, names[i], 64, 0, pulseEvent, false, false,
                                                                    &observed))
                              .IsOk(),
                          "stage-cap add 64");
                }
                CHECK(app->AddPlugin(OwnPlugin<CapFillerPlugin>(alloc, names[4], 1, 0, pulseEvent, true, false,
                                                                &observed))
                          .IsOk(),
                      "stage-cap add 257th");
                Result<void> r = app->Initialize();
                CHECK(!r && r.Code() == ErrorCode::OutOfCapacity && observed, "257th stage rejected OutOfCapacity");
                CHECK(app->Stopped() && app->Effects() == 0, "stage-cap unwound cleanly");
                h.MixU64(0x2567u);
                CHECK(alloc.ActiveCount() == baseAllocs + 6u,
                      "stage-cap only app + 5 plugin objects remain before app dtor");
            }
            CHECK(alloc.ActiveCount() == baseAllocs, "stage-cap 0 leaks after app dtor");
        }
        // 5 plugins: 4 x 64 = 256 events, 5th tries 1 event -> OutOfCapacity, full unwind, 0 leaks!
        {
            const uint64_t baseAllocs = alloc.ActiveCount();
            {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &alloc;
                Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
                CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "event-cap Inject");
                bool observed = false;
                const char* names[5] = {"EF0", "EF1", "EF2", "EF3", "EF4"};
                for (unsigned i = 0; i < 4; ++i) {
                    CHECK(app->AddPlugin(OwnPlugin<CapFillerPlugin>(alloc, names[i], 0, 64, pulseEvent, false, false,
                                                                    &observed))
                              .IsOk(),
                          "event-cap add 64");
                }
                CHECK(app->AddPlugin(OwnPlugin<CapFillerPlugin>(alloc, names[4], 0, 1, pulseEvent, false, true,
                                                                &observed))
                          .IsOk(),
                      "event-cap add 257th");
                Result<void> r = app->Initialize();
                CHECK(!r && r.Code() == ErrorCode::OutOfCapacity && observed, "257th event rejected OutOfCapacity");
                CHECK(app->Stopped() && app->Effects() == 0, "event-cap unwound cleanly");
                h.MixU64(0x256Eu);
                CHECK(alloc.ActiveCount() == baseAllocs + 6u,
                      "event-cap only app + 5 plugin objects remain before app dtor");
            }
            CHECK(alloc.ActiveCount() == baseAllocs, "event-cap 0 leaks after app dtor");
        }
        ++outCases;
    }

    // 4E. Token epoch monotonicity, stale token rejection, 5x concurrent borrow drain gate,
    //     mid-frame Shutdown() + mid-Emit Shutdown() deferral
    {
        struct GateState {
            EngineApp* app = nullptr;
            bool triggerStageShutdown = false;
            bool triggerEventShutdown = false;
            uint32_t stageFirstHits = 0;
            uint32_t stagePostHits = 0;
            uint32_t event1Hits = 0;
            uint32_t event2Hits = 0;
            uint32_t shutdownHits = 0;
        };
        class GatePlugin final : public IPlugin {
        public:
            GatePlugin(StringName evId, GateState& st) noexcept : m_evId(evId), m_st(st) {}
            StringView Name() const override {
                return "GateMod";
            }
            Result<void> Build(PluginContext& ctx) override {
                Result<void> r1 = ctx.RegisterStageSystem(
                    Stage::First, "G_First",
                    Callback<void(float)>{
                        [](void* c, float) {
                            auto* s = static_cast<GateState*>(c);
                            ++s->stageFirstHits;
                            if (s->triggerStageShutdown) {
                                s->app->Shutdown();
                            }
                        },
                        &m_st},
                    0);
                if (!r1) {
                    return r1;
                }
                Result<void> r2 = ctx.RegisterStageSystem(
                    Stage::PostUpdate, "G_Post",
                    Callback<void(float)>{[](void* c, float) { ++static_cast<GateState*>(c)->stagePostHits; }, &m_st},
                    0);
                if (!r2) {
                    return r2;
                }
                Result<void> e1 = ctx.SubscribeControlEvent(
                    m_evId, Callback<void(Span<const uint8_t>)>{
                                [](void* c, Span<const uint8_t>) {
                                    auto* s = static_cast<GateState*>(c);
                                    ++s->event1Hits;
                                    if (s->triggerEventShutdown) {
                                        s->app->Shutdown();
                                    }
                                },
                                &m_st});
                if (!e1) {
                    return e1;
                }
                return ctx.SubscribeControlEvent(
                    m_evId, Callback<void(Span<const uint8_t>)>{
                                [](void* c, Span<const uint8_t>) { ++static_cast<GateState*>(c)->event2Hits; }, &m_st});
            }
            void Shutdown(PluginContext&) override {
                ++m_st.shutdownHits;
            }

        private:
            StringName m_evId;
            GateState& m_st;
        };

        pal::HeadlessHost host;
        pal::PlatformHostServices hs = host.Services();
        hs.memory = &alloc;
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = true});
        CHECK(static_cast<bool>(app), "gate MakeUnique");
        GateState gs{app.Get()};
        CHECK(app->Inject(hs).IsOk(), "gate Inject");
        CHECK(app->AddPlugin(OwnPlugin<GatePlugin>(alloc, pulseEvent, gs)).IsOk(), "gate AddPlugin");

        // Epoch 1: 5 concurrent borrows defer Shutdown until 5th Leave + Shutdown retry
        CHECK(app->Initialize().IsOk(), "gate Init #1");
        const uint64_t tok1 = app->Token();
        CHECK(tok1 == 1, "epoch 1 token");
        for (unsigned i = 0; i < 5; ++i) {
            CHECK(app->TryEnter(tok1), "TryEnter 5x");
        }
        CHECK(!app->TryEnter(tok1 + 99u), "wrong token rejected");
        app->Shutdown();
        CHECK(!app->Stopped() && !app->Published(), "Draining while 5 borrows active");
        CHECK(!app->TryEnter(tok1), "TryEnter rejected during Draining");
        CHECK(gs.shutdownHits == 0, "no Shutdown while borrowed");
        // Emit and StepFixedTicks rejected during Draining
        app->Emit(pulseEvent);
        CHECK(gs.event1Hits == 0 && gs.event2Hits == 0, "Emit suppressed during Draining");
        CHECK(!app->StepFixedTicks(1) && app->StepFixedTicks(1).Code() == ErrorCode::InvalidState,
              "StepFixedTicks rejected during Draining");
        for (unsigned i = 0; i < 4; ++i) {
            app->Leave();
            app->Shutdown();
            CHECK(!app->Stopped() && gs.shutdownHits == 0, "still draining with remaining borrows");
        }
        app->Leave();
        app->Shutdown();
        CHECK(app->Stopped() && gs.shutdownHits == 1, "Shutdown completed after 5th Leave");

        // Epoch 2: Stale tok1 rejected, mid-frame Shutdown stops remaining stages & returns Canceled
        CHECK(app->Initialize().IsOk(), "gate Init #2");
        const uint64_t tok2 = app->Token();
        CHECK(tok2 == 2, "epoch 2 token strictly incremented");
        CHECK(!app->TryEnter(tok1), "stale epoch 1 token rejected in epoch 2");
        gs.triggerStageShutdown = true;
        Result<void> midFrameRes = app->StepFixedTicks(2);
        CHECK(!midFrameRes && midFrameRes.Code() == ErrorCode::Canceled, "mid-frame Shutdown returned Canceled");
        CHECK(gs.stageFirstHits == 1 && gs.stagePostHits == 0, "subsequent stages skipped after mid-frame Shutdown");
        CHECK(app->CurrentTick() == 0 && app->LastFrameReport().committedSteps == 0 &&
                  app->LastFrameReport().failedStage == Stage::First &&
                  app->LastFrameReport().firstError.code == ErrorCode::Canceled,
              "incomplete step aborted by Shutdown must NOT advance CurrentTick");
        CHECK(!app->Stopped() && gs.shutdownHits == 1, "deferred during frame borrow until retry Shutdown");
        app->Shutdown();
        CHECK(app->Stopped() && gs.shutdownHits == 2, "post-frame Shutdown retry unwound cleanly");

        // Epoch 3: Mid-Emit Shutdown stops second subscriber, defers unload until Emit returns & Shutdown retried
        gs.triggerStageShutdown = false;
        gs.triggerEventShutdown = true;
        CHECK(app->Initialize().IsOk(), "gate Init #3");
        CHECK(app->Token() == 3, "epoch 3 token");
        app->Emit(pulseEvent);
        CHECK(gs.event1Hits == 1 && gs.event2Hits == 0, "second subscriber skipped after mid-Emit Shutdown");
        CHECK(!app->Stopped() && gs.shutdownHits == 2, "deferred during Emit borrow");
        app->Shutdown();
        CHECK(app->Stopped() && gs.shutdownHits == 3, "post-Emit Shutdown retry unwound cleanly");

        // Post-Shutdown Emit delivers 0 events
        app->Emit(pulseEvent);
        CHECK(gs.event1Hits == 1 && gs.event2Hits == 0, "post-Shutdown Emit is no-op");
        h.MixU64(tok1);
        h.MixU64(tok2);
        h.MixU64(gs.shutdownHits);
        ++outCases;
    }

    // 4F. Four Clock Domains (FrameTimeView, InterpolationAlpha, paused uiUnscaledDt > 0, legacy float stage compat)
    {
        struct ClockCapture {
            EngineApp* app = nullptr;
            FrameTimeView inUpdate{};
            FrameTimeView inRender{};
            float legacyFixedDt = -1.0f;
            float legacyUpdateDt = -1.0f;
            float alphaInUpdate = -1.0f;
            uint32_t fixedCalls = 0;
            uint32_t updateCalls = 0;
        };
        class FourClockPlugin final : public IPlugin {
        public:
            explicit FourClockPlugin(ClockCapture& cap) noexcept : m_cap(cap) {}
            StringView Name() const override { return "FourClock"; }
            Result<void> Build(PluginContext& ctx) override {
                Result<void> r = ctx.RegisterStageSystem(
                    Stage::FixedUpdate, "FC_Fixed",
                    {[](void* p, float dt) {
                         auto* c = static_cast<ClockCapture*>(p);
                         c->legacyFixedDt = dt;
                         ++c->fixedCalls;
                     },
                     &m_cap});
                if (!r) {
                    return r;
                }
                r = ctx.RegisterStageSystem(
                    Stage::Update, "FC_Update",
                    {[](void* p, float dt) {
                         auto* c = static_cast<ClockCapture*>(p);
                         c->legacyUpdateDt = dt;
                         c->inUpdate = c->app->CurrentFrameTime();
                         c->alphaInUpdate = c->app->InterpolationAlpha();
                         ++c->updateCalls;
                     },
                     &m_cap});
                if (!r) {
                    return r;
                }
                return ctx.RegisterStageSystem(
                    Stage::Render, "FC_Render",
                    {[](void* p, float) {
                         auto* c = static_cast<ClockCapture*>(p);
                         c->inRender = c->app->CurrentFrameTime();
                     },
                     &m_cap});
            }

        private:
            ClockCapture& m_cap;
        };

        const uint64_t baseAllocs = alloc.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 0.010; // 10ms
            cfg.maxFrameDelta = 0.095;     // 95ms
            cfg.maxSubSteps = 4;
            cfg.headless = false;

            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            ClockCapture cap{app.Get()};
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "4F setup");
            CHECK(app->AddPlugin(OwnPlugin<FourClockPlugin>(alloc, cap)).IsOk(), "4F plugin");
            CHECK(app->Initialize().IsOk(), "4F init");
            CHECK(app->Registry().HasInjectedAllocator(), "4F EngineApp injects host allocator into ServiceRegistry");

            // Initial FrameTimeView after Initialize() before first frame
            const FrameTimeView ftInit = app->CurrentFrameTime();
            CHECK(ftInit.fixedDt == 0.010 && ftInit.visualDt == 0.0f && ftInit.uiUnscaledDt == 0.0f &&
                      ftInit.interpolationAlpha == 0.0f && app->InterpolationAlpha() == 0.0f,
                  "4F initial FrameTimeView clean");

            // Frame 1: 15ms -> 1 fixed step (10ms) + 5ms remainder -> alpha == 0.5f
            CHECK(app->Tick(0.015).IsOk() && app->CurrentTick() == 1 && cap.fixedCalls == 1 && cap.updateCalls == 1,
                  "4F Tick(15ms)");
            CHECK(fabs(cap.legacyFixedDt - 0.010f) < 1e-6f && fabs(cap.legacyUpdateDt - 0.015f) < 1e-6f,
                  "4F legacy float stage signature preserved");
            CHECK(cap.inUpdate.fixedDt == 0.010 && fabs(cap.inUpdate.visualDt - 0.015f) < 1e-6f &&
                      fabs(cap.inUpdate.uiUnscaledDt - 0.015f) < 1e-6f &&
                      fabs(cap.inUpdate.interpolationAlpha - 0.5f) < 1e-6f &&
                      fabs(cap.alphaInUpdate - 0.5f) < 1e-6f,
                  "4F Update observes exact FrameTimeView & 0.5 alpha");
            CHECK(fabs(cap.inRender.interpolationAlpha - 0.5f) < 1e-6f &&
                      fabs(app->InterpolationAlpha() - 0.5f) < 1e-6f &&
                      fabs(app->CurrentFrameTime().interpolationAlpha - 0.5f) < 1e-6f,
                  "4F Render and post-Tick observe 0.5 alpha");

            // Frame 2: +5ms -> completes tick 2, 0 remainder -> alpha == 0.0f
            CHECK(app->Tick(0.005).IsOk() && app->CurrentTick() == 2, "4F Tick(5ms)");
            CHECK(app->InterpolationAlpha() == 0.0f && app->CurrentFrameTime().interpolationAlpha == 0.0f &&
                      fabs(app->CurrentFrameTime().visualDt - 0.005f) < 1e-6f &&
                      fabs(app->CurrentFrameTime().uiUnscaledDt - 0.005f) < 1e-6f,
                  "4F alpha returns to 0.0f on exact step boundary");

            // Frame 3: Clamped + substep capped (120ms -> clamped 95ms, 4 steps, 50ms dropped, 5ms remainder -> alpha 0.5)
            CHECK(app->Tick(0.120).IsOk() && app->CurrentTick() == 6, "4F Tick(120ms) clamp+substep");
            CHECK(fabs(app->CurrentFrameTime().visualDt - 0.095f) < 1e-6f &&
                      fabs(app->CurrentFrameTime().uiUnscaledDt - 0.095f) < 1e-6f &&
                      fabs(app->InterpolationAlpha() - 0.5f) < 1e-6f,
                  "4F clamped visualDt/uiUnscaledDt=0.095 and post-drop alpha=0.5");

            // Paused frame: simulation frozen (0 fixed ticks, visualDt=0, alpha=0), uiUnscaledDt stays > 0!
            host.NotifyPause(true);
            CHECK(app->Tick(0.016).IsOk() && app->CurrentTick() == 6, "4F paused Tick(16ms) freezes sim");
            CHECK(cap.legacyUpdateDt == 0.0f && cap.inUpdate.visualDt == 0.0f &&
                      cap.inUpdate.interpolationAlpha == 0.0f && app->InterpolationAlpha() == 0.0f &&
                      fabs(cap.inUpdate.uiUnscaledDt - 0.016f) < 1e-6f &&
                      cap.inUpdate.uiUnscaledDt > 0.0f &&
                      fabs(app->CurrentFrameTime().uiUnscaledDt - 0.016f) < 1e-6f,
                  "4F paused keeps uiUnscaledDt > 0 while visualDt == 0 and alpha == 0");

            // Paused long frame: uiUnscaledDt is clamped to maxFrameDelta (0.095s)
            CHECK(app->Tick(5.0).IsOk() && app->CurrentTick() == 6, "4F paused Tick(5s)");
            CHECK(cap.inUpdate.visualDt == 0.0f && fabs(cap.inUpdate.uiUnscaledDt - 0.095f) < 1e-6f &&
                      app->InterpolationAlpha() == 0.0f,
                  "4F paused long frame clamps uiUnscaledDt to maxFrameDelta");

            // Unpause first realtime frame: suppressed simulation baseline reset, uiUnscaledDt clamped, visualDt == 0
            host.NotifyPause(false);
            CHECK(app->Tick(3600.0).IsOk() && app->CurrentTick() == 6 && app->LastFrameReport().suppressed,
                  "4F resume first frame suppressed");
            CHECK(app->CurrentFrameTime().visualDt == 0.0f &&
                      fabs(app->CurrentFrameTime().uiUnscaledDt - 0.095f) < 1e-6f &&
                      app->InterpolationAlpha() == 0.0f,
                  "4F resume first frame clamps uiUnscaledDt and keeps visualDt == 0");

            // StepFixedTicks: visualDt == 0, uiUnscaledDt == 0, fixedDt == 0.010
            CHECK(app->StepFixedTicks(2).IsOk() && app->CurrentTick() == 8, "4F StepFixedTicks(2)");
            CHECK(app->CurrentFrameTime().fixedDt == 0.010 && app->CurrentFrameTime().visualDt == 0.0f &&
                      app->CurrentFrameTime().uiUnscaledDt == 0.0f && app->InterpolationAlpha() == 0.0f,
                  "4F StepFixedTicks sets visualDt/uiUnscaledDt=0");

            app->Shutdown();
            CHECK(app->Stopped() && app->CurrentFrameTime().fixedDt == 0.0 && app->InterpolationAlpha() == 0.0f,
                  "4F Shutdown resets FrameTimeView");
            h.MixU64(0x4F04u);
        }
        CHECK(alloc.ActiveCount() == baseAllocs, "4F 0 leaks");
        ++outCases;
    }

    // 4G. Tiny maxFrameDelta / fixedDeltaSeconds edge case (m_maxFrameTicks == 0 must clamp to >= 1)
    {
        const uint64_t baseAllocs = alloc.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 1e-16; // SecondsToTicks(1e-16) == 0 -> clamps to 1 tick
            cfg.maxFrameDelta = 1e-16;     // SecondsToTicks(1e-16) == 0 -> must clamp to 1 tick (not 0!)
            cfg.maxSubSteps = 4;
            cfg.headless = true;

            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk() && app->Initialize().IsOk(), "4G tiny config init");
            CHECK(app->FixedStepTicks() == 1 && app->MaxFrameTicks() == 1,
                  "4G m_stepTicks and m_maxFrameTicks both clamped to >= 1");

            // Must advance 1 tick instead of dropping 100% forever when m_maxFrameTicks was 0!
            CHECK(app->Tick(0.001).IsOk(), "4G Tick(1ms) succeeds");
            const FrameReport rep = app->LastFrameReport();
            CHECK(app->CurrentTick() == 1 && rep.committedSteps == 1 && app->PendingBacklogTicks() == 0,
                  "4G advances 1 tick with non-zero m_maxFrameTicks");
            CHECK(rep.beginAccumulatorTicks + rep.inputTicks ==
                      static_cast<uint64_t>(rep.committedSteps) * app->FixedStepTicks() + rep.endAccumulatorTicks +
                          rep.clampDroppedTicks + rep.substepDroppedTicks,
                  "4G exact integer conservation holds on m_maxFrameTicks == 1");
            app->Shutdown();
            CHECK(app->Stopped(), "4G Shutdown clean");
            h.MixU64(0x4601u);
        }
        CHECK(alloc.ActiveCount() == baseAllocs, "4G 0 leaks");
        ++outCases;
    }

    outHash = h.value;
    return true;
}

// ============================================================================
// Suite 5: RELOAD_200X (200 full reload cycles, 0 Foundation leaks, bounded peak)
// ============================================================================
bool RunSuiteReload200x(TrackedAllocator& alloc, MemoryAccounting& accounting, MemoryDomainId domain,
                        StringName pulseEvent, uint64_t& outHash, uint32_t& outCycles, uint64_t& outPeakWindow1,
                        uint64_t& outPeakWindow2) {
    Hasher h;
    outCycles = 0;
    outPeakWindow1 = 0;
    outPeakWindow2 = 0;

    Pcg32 rng(UINT64_C(0x202612156E000005), 31);
    NodeSpec specs[8]{};
    BuildEightNodeSpecs(specs);

    // Phase A: 100 fresh EngineApp create -> build -> tick -> drain -> shutdown -> destroy cycles
    // Phase B: 100 same-EngineApp Initialize -> tick -> drain -> Shutdown reload cycles (on 10 app batches x 10 reloads)
    // Total = 200 full reload cycles!
    constexpr unsigned kFreshCycles = 100;
    constexpr unsigned kReuseBatches = 10;
    constexpr unsigned kReloadsPerBatch = 10;

    auto runOneCycle = [&](EngineApp& app, LifecycleTrace& trace, FaultControl& faults,
                           unsigned cycleIdx, uint64_t appBaseAllocs, uint64_t appBaseBytes) -> bool {
        // Every 4th cycle injects a mid-init fault first, verifies full rollback, then retries!
        if ((cycleIdx % 4u) == 0u) {
            faults.Reset();
            const unsigned failTarget = static_cast<unsigned>(cycleIdx % 8u);
            const unsigned kind = (cycleIdx / 4u) % 3u;
            trace.ClearRun();
            if (kind == 0u) {
                faults.mode[failTarget] = FaultMode::FailPostEffect;
                Result<void> fr = app.Initialize();
                CHECK(!fr && fr.Code() == ErrorCode::InternalError, "reload200x mid-init fail");
            } else if (kind == 1u) {
                faults.mode[failTarget] = FaultMode::CancelStartup;
                Result<void> fr = app.Initialize();
                CHECK(!fr && fr.Code() == ErrorCode::Canceled, "reload200x cancel startup");
            } else {
                alloc.ResetArmTrigger();
                alloc.ArmFailAfter(static_cast<uint32_t>(cycleIdx % 25u));
                Result<void> fr = app.Initialize();
                alloc.DisarmFail();
                CHECK(!fr && fr.Code() == ErrorCode::OutOfMemory, "reload200x OOM rollback");
            }
            CHECK(app.Stopped() && app.Services() == 0 && app.Effects() == 0 && trace.livePayloads == 0,
                  "reload200x rollback zero residue");
            CHECK(alloc.ActiveCount() == appBaseAllocs && alloc.ActiveBytes() == appBaseBytes,
                  "reload200x rollback exact alloc baseline");
            faults.Reset();
        }

        trace.ClearRun();
        CHECK(app.Initialize().IsOk() && app.Published(), "reload200x Initialize");
        CHECK(app.Services() == 8 && trace.buildOrderLen == 8 && !trace.serviceVisibilityError,
              "reload200x 8 plugins built");

        const uint64_t liveBytes = alloc.ActiveBytes();
        if (cycleIdx < 100) {
            if (liveBytes > outPeakWindow1) {
                outPeakWindow1 = liveBytes;
            }
        } else {
            if (liveBytes > outPeakWindow2) {
                outPeakWindow2 = liveBytes;
            }
        }

        const uint8_t tagBytes[4] = {
            static_cast<uint8_t>(cycleIdx & 0xFFu),
            static_cast<uint8_t>((cycleIdx >> 8u) & 0xFFu),
            0xA5,
            0x5A,
        };
        app.Emit(pulseEvent, {tagBytes, 4});
        CHECK(app.Tick(0.05).IsOk(), "reload200x Tick");
        CHECK(app.StepFixedTicks(2).IsOk(), "reload200x StepFixedTicks(2)");

        // Exercise borrow gate during shutdown
        const uint64_t tok = app.Token();
        CHECK(app.TryEnter(tok), "reload200x TryEnter");
        app.Shutdown();
        CHECK(!app.Stopped(), "reload200x deferred while borrowed");
        app.Leave();
        app.Shutdown();
        CHECK(app.Stopped() && app.Services() == 0 && app.Effects() == 0 && trace.livePayloads == 0,
              "reload200x Shutdown zero residue");
        CHECK(trace.shutdownOrderLen == 8 && !trace.serviceVisibilityError, "reload200x 8 shutdowns clean");
        for (unsigned k = 0; k < 8; ++k) {
            CHECK(trace.shutdownOrder[k] == trace.buildOrder[7u - k], "reload200x exact reverse teardown");
        }
        CHECK(alloc.ActiveCount() == appBaseAllocs && alloc.ActiveBytes() == appBaseBytes,
              "reload200x post-Shutdown exact alloc baseline");
        CHECK(alloc.InvalidDeallocs() == 0 && alloc.CrossDeallocs() == 0, "reload200x 0 invalid/cross deallocs");

        h.MixU64(cycleIdx);
        h.MixU64(app.CurrentTick());
        h.MixU64(tok);
        for (unsigned k = 0; k < 8; ++k) {
            h.MixU64((static_cast<uint64_t>(trace.buildOrder[k]) << 8u) | trace.shutdownOrder[k]);
        }
        ++outCycles;
        return true;
    };

    // Phase A: 100 fresh EngineApp cycles with deterministic Fisher-Yates shuffled registration order
    for (unsigned c = 0; c < kFreshCycles; ++c) {
        const uint64_t baseAllocs = alloc.ActiveCount();
        const uint64_t baseBytes = alloc.ActiveBytes();
        unsigned order[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        for (unsigned i = 7; i > 0; --i) {
            const unsigned j = rng.NextU32() % (i + 1u);
            std::swap(order[i], order[j]);
        }
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            ServiceBank bank;
            LifecycleTrace trace;
            FaultControl faults;
            faults.Reset();

            Unique<EngineApp> app =
                MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = ((c & 1u) == 0u), .workers = 0});
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "fresh200x setup");
            for (unsigned i = 0; i < 8; ++i) {
                const unsigned nid = order[i];
                NodeSpec sp = specs[nid];
                sp.payload1Bytes = 64u + ((c + nid) % 5u) * 32u;
                sp.payload2Bytes = 48u + ((c + nid) % 4u) * 16u;
                CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, sp, pulseEvent, alloc, bank, trace, &faults)).IsOk(),
                      "fresh200x AddPlugin");
            }
            const uint64_t appBaseAllocs = alloc.ActiveCount();
            const uint64_t appBaseBytes = alloc.ActiveBytes();
            if (!runOneCycle(*app, trace, faults, c, appBaseAllocs, appBaseBytes)) {
                return false;
            }
            CHECK(host.heap.ActiveCount() == 0 && host.heap.ActiveBytes() == 0, "fresh200x host heap 0 leaks");
        }
        CHECK(alloc.ActiveCount() == baseAllocs && alloc.ActiveBytes() == baseBytes, "fresh200x cycle 0 leaks");
    }

    // Phase B: 10 batches x 10 same-app reloads = 100 same-app reload cycles
    for (unsigned b = 0; b < kReuseBatches; ++b) {
        const uint64_t baseAllocs = alloc.ActiveCount();
        const uint64_t baseBytes = alloc.ActiveBytes();
        unsigned order[8] = {0, 1, 2, 3, 4, 5, 6, 7};
        for (unsigned i = 7; i > 0; --i) {
            const unsigned j = rng.NextU32() % (i + 1u);
            std::swap(order[i], order[j]);
        }
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            ServiceBank bank;
            LifecycleTrace trace;
            FaultControl faults;
            faults.Reset();

            Unique<EngineApp> app =
                MakeUnique<EngineApp>(alloc.Context(), EngineConfig{.headless = ((b & 1u) == 0u), .workers = 0});
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "reuse200x setup");
            for (unsigned i = 0; i < 8; ++i) {
                CHECK(app->AddPlugin(OwnPlugin<DagPlugin>(alloc, specs[order[i]], pulseEvent, alloc, bank, trace,
                                                          &faults))
                          .IsOk(),
                      "reuse200x AddPlugin");
            }
            const uint64_t appBaseAllocs = alloc.ActiveCount();
            const uint64_t appBaseBytes = alloc.ActiveBytes();
            for (unsigned r = 0; r < kReloadsPerBatch; ++r) {
                const unsigned cycleIdx = kFreshCycles + b * kReloadsPerBatch + r;
                if (!runOneCycle(*app, trace, faults, cycleIdx, appBaseAllocs, appBaseBytes)) {
                    return false;
                }
            }
            CHECK(host.heap.ActiveCount() == 0 && host.heap.ActiveBytes() == 0, "reuse200x host heap 0 leaks");
        }
        CHECK(alloc.ActiveCount() == baseAllocs && alloc.ActiveBytes() == baseBytes, "reuse200x batch 0 leaks");
    }

    CHECK(outCycles == 200, "completed exact 200 reload cycles");
    // Peak memory in second 100 cycles must stay bounded (no monotonic memory creep!)
    CHECK(outPeakWindow1 > 0 && outPeakWindow2 > 0 && outPeakWindow2 <= outPeakWindow1,
          "peak active bytes bounded across 200 reloads");
    const MemoryDomainStats ds = accounting.Stats(domain);
    CHECK(ds.allocationCount > 0 && ds.allocationCount >= ds.releaseCount, "domain stats active");

    outHash = h.value;
    return true;
}

// ============================================================================
// Suite 6: FIXED_STEP_ACCOUNTING (docs/kernel.md §3.3-3.4 + C22-02 PostUpdate
//          final confirmation boundary, integer conservation, first-error stop,
//          pause/resume/StepFixedTicks isolation, 30/60/120 Hz invariance)
// ============================================================================
bool RunSuiteFixedStepAccounting(TrackedAllocator& alloc, uint64_t& outHash, uint32_t& outCases) {
    Hasher h;
    outCases = 0;

    auto checkConservation = [](const EngineApp& app, const FrameReport& r) noexcept -> bool {
        if (!r.realtime || r.suppressed || r.droppedOverflowSeconds > 0.0) {
            return true;
        }
        const uint64_t lhs = r.beginAccumulatorTicks + r.inputTicks;
        const uint64_t rhs = static_cast<uint64_t>(r.committedSteps) * app.FixedStepTicks() + r.endAccumulatorTicks +
                             r.clampDroppedTicks + r.substepDroppedTicks;
        return lhs == rhs && (r.endTick - r.startTick) == r.committedSteps &&
               r.endAccumulatorTicks == app.PendingBacklogTicks();
    };

    // 6A. Integer conservation equation (h=10ms, L=95ms, maxSteps=4, d=120ms -> 4 steps, 75ms drop, 5ms rem, +5ms -> 1 step)
    //     plus 300ms 60Hz jitter exactness and 30/60/120 Hz identical step & event trajectory.
    {
        const uint64_t baseAllocs = alloc.ActiveCount();
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 0.010;
            cfg.maxFrameDelta = 0.095;
            cfg.maxSubSteps = 4;
            cfg.headless = true;

            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk() && app->Initialize().IsOk(), "6A setup");
            CHECK(app->FixedStepTicks() == UINT64_C(1440000000000), "6A 10ms exact stepTicks");

            const uint64_t allocsBeforeHot = alloc.TotalAllocs();
            CHECK(app->Tick(0.120).IsOk(), "6A Tick(120ms)");
            const FrameReport r1 = app->LastFrameReport();
            CHECK(app->CurrentTick() == 4 && r1.committedSteps == 4, "6A 120ms -> 4 steps");
            CHECK(r1.clampDroppedTicks == UINT64_C(3600000000000), "6A clamp dropped exact 25ms");
            CHECK(r1.substepDroppedTicks == UINT64_C(7200000000000), "6A substep dropped exact 50ms");
            CHECK(app->PendingBacklogTicks() == UINT64_C(720000000000), "6A remainder exact 5ms");
            CHECK(fabs(app->DroppedBacklogSeconds() - 0.075) == 0.0, "6A total dropped exact 75ms");
            CHECK(fabs(app->PendingBacklogSeconds() - 0.005) == 0.0, "6A remainder seconds exact 5ms");
            CHECK(checkConservation(*app, r1), "6A conservation 120ms");

            CHECK(app->Tick(0.005).IsOk(), "6A Tick(5ms)");
            const FrameReport r2 = app->LastFrameReport();
            CHECK(app->CurrentTick() == 5 && r2.committedSteps == 1, "6A +5ms -> exact 1 step");
            CHECK(app->PendingBacklogTicks() == 0, "6A remainder 0 after +5ms");
            CHECK(r2.clampDroppedTicks == 0 && r2.substepDroppedTicks == 0, "6A +5ms 0 new drop");
            CHECK(fabs(app->DroppedBacklogSeconds() - 0.075) == 0.0, "6A dropped unchanged");
            CHECK(checkConservation(*app, r2), "6A conservation +5ms");
            CHECK(alloc.TotalAllocs() == allocsBeforeHot, "6A hot Tick performs 0 heap allocations");

            h.MixU64(r1.clampDroppedTicks);
            h.MixU64(r1.substepDroppedTicks);
            h.MixU64(r1.endAccumulatorTicks);
            app->Shutdown();
            CHECK(app->Stopped(), "6A Shutdown");
        }
        CHECK(alloc.ActiveCount() == baseAllocs, "6A 0 leaks");

        // 300ms jittered 60Hz sequence (fix-kernel-t09 regression guard: must hit exact 18 ticks, not 17!)
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{};
            cfg.fixedDeltaSeconds = 1.0 / 60.0;
            cfg.maxFrameDelta = 0.25;
            cfg.maxSubSteps = 4;
            cfg.headless = true;

            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk() && app->Initialize().IsOk(), "6A jitter setup");
            const double jitterMs[18] = {15.0, 18.0, 17.0, 16.0, 19.0, 15.0, 17.0, 16.0, 17.0,
                                         15.0, 18.0, 17.0, 16.0, 19.0, 15.0, 17.0, 16.0, 17.0}; // sum == 300.0 ms
            for (unsigned i = 0; i < 18; ++i) {
                CHECK(app->Tick(jitterMs[i] * 0.001).IsOk(), "6A jitter Tick");
                CHECK(checkConservation(*app, app->LastFrameReport()), "6A jitter conservation");
            }
            CHECK(app->CurrentTick() == 18 && app->PendingBacklogTicks() == 0 && app->DroppedBacklogSeconds() == 0.0,
                  "6A 300ms jitter at 60Hz produces exact 18 ticks and 0 remainder");
            app->Shutdown();
        }

        // 30 / 60 / 120 Hz display-rate grouping with identical step-by-step state & event trajectory
        {
            struct SimState {
                uint64_t stepHashes[128]{};
                uint32_t eventCount = 0;
                uint64_t accState = UINT64_C(0x123456789ABCDEF0);
                uint64_t committedCount = 0;
            };
            class SimRatePlugin final : public IPlugin {
            public:
                explicit SimRatePlugin(SimState& st) noexcept : m_st(st) {}
                StringView Name() const override { return "SimRate"; }
                Result<void> Build(PluginContext& ctx) override {
                    Result<void> r = ctx.RegisterFixedSystem(
                        FixedPhase::Decision, "RateSim",
                        {[](void* p, float) {
                             auto* s = static_cast<SimState*>(p);
                             const uint64_t next = s->committedCount + 1;
                             s->accState = s->accState * UINT64_C(6364136223846793005) + next * 17u + 1u;
                             if ((next % 5u) == 0u) {
                                 ++s->eventCount;
                             }
                         },
                         &m_st});
                    if (!r) {
                        return r;
                    }
                    return ctx.RegisterFixedStepCommit(
                        {[](void* p, uint64_t tick) {
                             auto* s = static_cast<SimState*>(p);
                             if (tick > 0 && tick <= 128) {
                                 s->stepHashes[tick - 1] = s->accState ^ (static_cast<uint64_t>(s->eventCount) << 32u);
                             }
                             s->committedCount = tick;
                         },
                         &m_st});
                }

            private:
                SimState& m_st;
            };

            const unsigned rates[3] = {30u, 60u, 120u};
            SimState results[3]{};
            for (unsigned ri = 0; ri < 3; ++ri) {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &alloc;
                EngineConfig cfg{};
                cfg.fixedDeltaSeconds = 1.0 / 60.0;
                cfg.maxFrameDelta = 0.25;
                cfg.maxSubSteps = 4;
                cfg.headless = true;

                Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
                CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "6A rate setup");
                CHECK(app->AddPlugin(OwnPlugin<SimRatePlugin>(alloc, results[ri])).IsOk(), "6A rate plugin");
                CHECK(app->Initialize().IsOk(), "6A rate init");
                const unsigned frames = rates[ri] * 2u; // 2.0 seconds => 120 fixed ticks
                const double frameDt = 1.0 / static_cast<double>(rates[ri]);
                for (unsigned f = 0; f < frames; ++f) {
                    CHECK(app->Tick(frameDt).IsOk(), "6A rate Tick");
                    CHECK(checkConservation(*app, app->LastFrameReport()), "6A rate conservation");
                }
                CHECK(app->CurrentTick() == 120 && app->PendingBacklogTicks() == 0 &&
                          app->DroppedBacklogSeconds() == 0.0,
                      "6A rate exact 120 ticks");
                app->Shutdown();
            }
            for (unsigned ri = 1; ri < 3; ++ri) {
                CHECK(results[ri].committedCount == results[0].committedCount &&
                          results[ri].eventCount == results[0].eventCount &&
                          results[ri].accState == results[0].accState,
                      "6A 30/60/120 Hz final state & event count identical");
                for (unsigned step = 0; step < 120; ++step) {
                    CHECK(results[ri].stepHashes[step] == results[0].stepHashes[step],
                          "6A 30/60/120 Hz step-by-step trajectory identical");
                }
            }
            h.MixU64(results[0].accState);
        }
        ++outCases;
    }

    // 6B & 6C. First-error stop (step 1/2/3 of 3 in First, FixedUpdate, PostUpdate, and LatePostUpdate plugin),
    //          PostUpdate final confirmation boundary, rollback hook, Tick(0) backlog drain, clamp+fail interaction,
    //          mid-step Shutdown rollback, and Render failure preserving committed prefix.
    {
        struct WorldHarness {
            EngineApp* app = nullptr;
            uint64_t committedWorldTick = 0;
            uint64_t stagedWorldTick = 0;
            uint32_t commitCalls = 0;
            uint32_t rollbackCalls = 0;
            uint64_t lastRollbackTick = 999;
            Stage lastRollbackStage = Stage::Last;
            ErrorCode lastRollbackCode = ErrorCode::Ok;
            uint32_t updateCalls = 0;
            uint32_t extractCalls = 0;
            uint32_t renderCalls = 0;
            uint32_t lastCalls = 0;
            uint32_t seqLog[64]{};
            unsigned seqLen = 0;
            bool recordSeq = false;
            bool abortInsideCommit = false;

            // Fault injection controls
            uint64_t failAtAttemptTick = 0; // 0 = disabled
            Stage failStage = Stage::FixedUpdate;
            bool failInLatePostPlugin = false;
            bool failWithSecondAbort = false;
            bool shutdownAtAttemptTick = false;
            bool failInRender = false;
            uint32_t committedHistory[16]{};
            unsigned committedHistoryLen = 0;

            void PushSeq(uint32_t tag) noexcept {
                if (recordSeq && seqLen < 64) {
                    seqLog[seqLen++] = tag;
                }
            }
            void ClearFaults() noexcept {
                failAtAttemptTick = 0;
                failInLatePostPlugin = false;
                failWithSecondAbort = false;
                shutdownAtAttemptTick = false;
                failInRender = false;
            }
        };

        class OwnerWorldPlugin final : public IPlugin {
        public:
            explicit OwnerWorldPlugin(WorldHarness& w) noexcept : m_w(w) {}
            StringView Name() const override { return "WorldOwner"; }
            Result<void> Build(PluginContext& ctx) override {
                // Verify RegisterFixedStepCommit rejects null onCommit
                Result<void> badNull = ctx.RegisterFixedStepCommit({});
                if (badNull || badNull.Code() != ErrorCode::InvalidArgument) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected null commit rejection"};
                }
                Result<void> r = ctx.RegisterStageSystem(
                    Stage::First, "W_First",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(1);
                         w->stagedWorldTick = w->app->CurrentTick();
                         if (w->failAtAttemptTick == w->stagedWorldTick && w->failStage == Stage::First) {
                             if (w->shutdownAtAttemptTick) {
                                 w->app->Shutdown();
                             } else {
                                 w->app->AbortFrame(Error{ErrorCode::IOError, "Test", "first-err", 11});
                                 if (w->failWithSecondAbort) {
                                     w->app->AbortFrame(Error{ErrorCode::OutOfMemory, "Test", "second-ignored", 99});
                                 }
                             }
                         }
                     },
                     &m_w},
                    0);
                if (!r) {
                    return r;
                }
                r = ctx.RegisterFixedSystem(
                    FixedPhase::Decision, "W_Fixed",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(2);
                         if (w->failAtAttemptTick == w->stagedWorldTick && w->failStage == Stage::FixedUpdate) {
                             if (w->shutdownAtAttemptTick) {
                                 w->app->Shutdown();
                             } else {
                                 w->app->AbortFrame(Error{ErrorCode::InvalidArgument, "Test", "fixed-err", 22});
                                 if (w->failWithSecondAbort) {
                                     w->app->AbortFrame(Error{ErrorCode::OutOfMemory, "Test", "second-ignored", 99});
                                 }
                             }
                         }
                     },
                     &m_w},
                    0);
                if (!r) {
                    return r;
                }
                r = ctx.RegisterStageSystem(
                    Stage::PostUpdate, "W_Post",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(3);
                         if (w->failAtAttemptTick == w->stagedWorldTick && w->failStage == Stage::PostUpdate &&
                             !w->failInLatePostPlugin) {
                             if (w->shutdownAtAttemptTick) {
                                 w->app->Shutdown();
                             } else {
                                 w->app->AbortFrame(Error{ErrorCode::InternalError, "Test", "post-err", 33});
                             }
                         }
                     },
                     &m_w},
                    0);
                if (!r) {
                    return r;
                }
                r = ctx.RegisterFixedStepCommit(
                    {[](void* p, uint64_t committedTick) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(5);
                         w->committedWorldTick = committedTick;
                         ++w->commitCalls;
                         if (w->committedHistoryLen < 16) {
                             w->committedHistory[w->committedHistoryLen++] = static_cast<uint32_t>(committedTick);
                         }
                         if (w->abortInsideCommit) {
                             // Must be ignored by contract (infallible post-commit boundary)
                             w->app->AbortFrame(Error{ErrorCode::InternalError, "Test", "ignored-in-commit", 77});
                         }
                     },
                     &m_w},
                    {[](void* p, uint64_t committedTick, Stage failedStage, Error firstErr) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(99);
                         w->stagedWorldTick = committedTick;
                         ++w->rollbackCalls;
                         w->lastRollbackTick = committedTick;
                         w->lastRollbackStage = failedStage;
                         w->lastRollbackCode = firstErr.code;
                     },
                     &m_w});
                if (!r) {
                    return r;
                }
                // Duplicate RegisterFixedStepCommit must fail AlreadyExists and preserve original
                Result<void> dupCommit = ctx.RegisterFixedStepCommit({[](void*, uint64_t) {}, nullptr});
                if (dupCommit || dupCommit.Code() != ErrorCode::AlreadyExists) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected dup commit rejection"};
                }
                r = ctx.RegisterStageSystem(
                    Stage::Update, "W_Update",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(6);
                         ++w->updateCalls;
                     },
                     &m_w},
                    0);
                if (!r) {
                    return r;
                }
                r = ctx.RegisterStageSystem(
                    Stage::Extract, "W_Extract",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(7);
                         ++w->extractCalls;
                     },
                     &m_w},
                    0);
                if (!r) {
                    return r;
                }
                r = ctx.RegisterStageSystem(
                    Stage::Render, "W_Render",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(8);
                         ++w->renderCalls;
                         if (w->failInRender) {
                             w->app->AbortFrame(Error{ErrorCode::DeviceLost, "Test", "render-lost", 88});
                         }
                     },
                     &m_w},
                    0);
                if (!r) {
                    return r;
                }
                return ctx.RegisterStageSystem(
                    Stage::Last, "W_Last",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(9);
                         ++w->lastCalls;
                     },
                     &m_w},
                    0);
            }

        private:
            WorldHarness& m_w;
        };

        class LatePostPlugin final : public IPlugin {
        public:
            explicit LatePostPlugin(WorldHarness& w) noexcept : m_w(w) {}
            StringView Name() const override { return "LatePost"; }
            Span<const StringView> Dependencies() const override {
                static const StringView deps[1] = {"WorldOwner"};
                return {deps, 1};
            }
            Result<void> Build(PluginContext& ctx) override {
                // Another plugin attempting to hijack the commit boundary must fail AlreadyExists
                Result<void> dupCommit = ctx.RegisterFixedStepCommit({[](void*, uint64_t) {}, nullptr});
                if (dupCommit || dupCommit.Code() != ErrorCode::AlreadyExists) {
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected cross-plugin dup commit rejection"};
                }
                return ctx.RegisterStageSystem(
                    Stage::PostUpdate, "Late_Post",
                    {[](void* p, float) {
                         auto* w = static_cast<WorldHarness*>(p);
                         w->PushSeq(4);
                         if (w->failAtAttemptTick == w->stagedWorldTick && w->failStage == Stage::PostUpdate &&
                             w->failInLatePostPlugin) {
                             if (w->shutdownAtAttemptTick) {
                                 w->app->Shutdown();
                             } else {
                                 w->app->AbortFrame(Error{ErrorCode::NotFound, "Test", "late-post-err", 44});
                             }
                         }
                     },
                     &m_w},
                    100);
            }

        private:
            WorldHarness& m_w;
        };

        // 6B.1: Verify exact callback order including ALL PostUpdate callbacks BEFORE onCommit, plus AbortFrame ignored in onCommit
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.250, .maxSubSteps = 4, .headless = false};
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            WorldHarness w{};
            w.app = app.Get();
            w.recordSeq = true;
            w.abortInsideCommit = true;
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "6B.1 setup");
            CHECK(app->AddPlugin(OwnPlugin<OwnerWorldPlugin>(alloc, w)).IsOk(), "6B.1 owner");
            CHECK(app->AddPlugin(OwnPlugin<LatePostPlugin>(alloc, w)).IsOk(), "6B.1 late");
            CHECK(app->Initialize().IsOk(), "6B.1 init");
            CHECK(app->Tick(0.010).IsOk(), "6B.1 Tick(10ms) ignores AbortFrame inside onCommit");
            // Expected: First(1) -> Fixed(2) -> W_Post(3) -> Late_Post(4) -> onCommit(5) -> Update(6) -> Extract(7) -> Render(8) -> Last(9)
            const uint32_t expected[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
            CHECK(w.seqLen == 9, "6B.1 exact 9-event sequence");
            for (unsigned i = 0; i < 9; ++i) {
                CHECK(w.seqLog[i] == expected[i], "6B.1 onCommit runs strictly after ALL PostUpdate callbacks");
            }
            CHECK(app->CurrentTick() == 1 && w.committedWorldTick == 1 && w.commitCalls == 1 && w.rollbackCalls == 0,
                  "6B.1 step 1 committed cleanly");
            // Shutdown + same-instance restart verifies RegisterFixedStepCommit is cleaned up by EffectScope!
            app->Shutdown();
            CHECK(app->Stopped() && app->Effects() == 0, "6B.1 Shutdown clean");
            CHECK(app->Initialize().IsOk(), "6B.1 same-instance re-Initialize re-registers commit hook");
            app->Shutdown();
            ++outCases;
        }

        // 6B.2: 3 steps (30ms / 10ms) failing at step 1, 2, or 3 across First, FixedUpdate, Owner PostUpdate, and LatePostUpdate!
        for (unsigned mode = 0; mode < 4; ++mode) {
            const Stage targetStage = mode == 0   ? Stage::First
                                      : mode == 1 ? Stage::FixedUpdate
                                                  : Stage::PostUpdate;
            const bool latePost = (mode == 3);
            const ErrorCode expectCode = mode == 0   ? ErrorCode::IOError
                                         : mode == 1 ? ErrorCode::InvalidArgument
                                         : mode == 2 ? ErrorCode::InternalError
                                                     : ErrorCode::NotFound;
            for (uint64_t failStep = 1; failStep <= 3; ++failStep) {
                pal::HeadlessHost host;
                pal::PlatformHostServices hs = host.Services();
                hs.memory = &alloc;
                EngineConfig cfg{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.250, .maxSubSteps = 4, .headless = false};
                Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
                WorldHarness w{};
                w.app = app.Get();
                w.failAtAttemptTick = failStep;
                w.failStage = targetStage;
                w.failInLatePostPlugin = latePost;
                w.failWithSecondAbort = true;
                CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "6B.2 setup");
                CHECK(app->AddPlugin(OwnPlugin<OwnerWorldPlugin>(alloc, w)).IsOk(), "6B.2 owner");
                CHECK(app->AddPlugin(OwnPlugin<LatePostPlugin>(alloc, w)).IsOk(), "6B.2 late");
                CHECK(app->Initialize().IsOk(), "6B.2 init");

                const uint64_t expectedCommitted = failStep - 1;
                const uint64_t expectedRemTicks = (4 - failStep) * app->FixedStepTicks(); // 30ms, 20ms, 10ms

                Result<void> res = app->Tick(0.030);
                CHECK(!res && res.Code() == expectCode, "6B.2 first error preserved (second AbortFrame ignored)");
                const FrameReport rf = app->LastFrameReport();
                CHECK(app->CurrentTick() == expectedCommitted && w.committedWorldTick == expectedCommitted,
                      "6B.2 committed prefix matches failStep-1");
                CHECK(rf.committedSteps == expectedCommitted && rf.hasError && rf.failedStage == targetStage &&
                          rf.failedAttemptTick == failStep && rf.firstError.code == expectCode,
                      "6B.2 FrameReport captures exact first error & stage");
                CHECK(w.commitCalls == expectedCommitted && w.rollbackCalls == 1 &&
                          w.lastRollbackTick == expectedCommitted && w.lastRollbackStage == targetStage &&
                          w.lastRollbackCode == expectCode && w.stagedWorldTick == expectedCommitted,
                      "6B.2 onCommit & onRollback exact counts and rollback state");
                CHECK(app->PendingBacklogTicks() == expectedRemTicks, "6B.2 remainder exact 30/20/10ms");
                CHECK(app->DroppedBacklogSeconds() == 0.0 && rf.clampDroppedTicks == 0 && rf.substepDroppedTicks == 0,
                      "6B.2 zero new dropped backlog on failure");
                CHECK(w.updateCalls == 0 && w.extractCalls == 0 && w.renderCalls == 0 && w.lastCalls == 0,
                      "6B.2 display stages skipped on fixed-step error");
                CHECK(checkConservation(*app, rf), "6B.2 conservation holds on failure");

                // Clear fault and drain backlog via Tick(0.0) without re-sending original frame delta!
                w.ClearFaults();
                CHECK(app->Tick(0.0).IsOk(), "6B.2 Tick(0) recovery drains remaining backlog");
                const FrameReport rr = app->LastFrameReport();
                CHECK(app->CurrentTick() == 3 && w.committedWorldTick == 3 && w.commitCalls == 3,
                      "6B.2 recovery reaches exact 3 ticks");
                CHECK(rr.committedSteps == (4 - failStep) && app->PendingBacklogTicks() == 0 &&
                          app->DroppedBacklogSeconds() == 0.0,
                      "6B.2 recovery drained exact remaining steps with 0 drop");
                CHECK(w.committedHistoryLen == 3 && w.committedHistory[0] == 1 && w.committedHistory[1] == 2 &&
                          w.committedHistory[2] == 3,
                      "6B.2 committed history matches fault-free [1,2,3]");
                CHECK(w.updateCalls == 1 && w.renderCalls == 1 && w.lastCalls == 1, "6B.2 display ran on recovery");
                CHECK(checkConservation(*app, rr), "6B.2 conservation holds on recovery");

                h.MixU64((mode << 8u) | static_cast<unsigned>(failStep));
                app->Shutdown();
            }
        }
        ++outCases;

        // 6B.3: Clamp + mid-step fail (h=10ms, L=95ms, maxSteps=4, d=120ms, fail on step 2 -> 25ms clamp drop,
        //       0 substep drop, 85ms remainder; Tick(0) executes 4 steps, drops 40ms, leaves 5ms)
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.095, .maxSubSteps = 4, .headless = true};
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            WorldHarness w{};
            w.app = app.Get();
            w.failAtAttemptTick = 2;
            w.failStage = Stage::PostUpdate;
            w.failInLatePostPlugin = true;
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "6B.3 setup");
            CHECK(app->AddPlugin(OwnPlugin<OwnerWorldPlugin>(alloc, w)).IsOk(), "6B.3 owner");
            CHECK(app->AddPlugin(OwnPlugin<LatePostPlugin>(alloc, w)).IsOk(), "6B.3 late");
            CHECK(app->Initialize().IsOk(), "6B.3 init");

            Result<void> r = app->Tick(0.120);
            CHECK(!r && r.Code() == ErrorCode::NotFound, "6B.3 step 2 late post fails");
            const FrameReport rf = app->LastFrameReport();
            CHECK(app->CurrentTick() == 1 && rf.committedSteps == 1, "6B.3 1 step committed");
            CHECK(rf.clampDroppedTicks == UINT64_C(3600000000000) && rf.substepDroppedTicks == 0,
                  "6B.3 keeps 25ms clamp drop, skips substep drop on error");
            CHECK(app->PendingBacklogTicks() == UINT64_C(12240000000000), "6B.3 85ms remainder preserved");
            CHECK(checkConservation(*app, rf), "6B.3 conservation on clamp+fail");

            w.ClearFaults();
            CHECK(app->Tick(0.0).IsOk(), "6B.3 Tick(0) drains backlog");
            const FrameReport rr = app->LastFrameReport();
            CHECK(app->CurrentTick() == 5 && rr.committedSteps == 4, "6B.3 Tick(0) commits 4 steps");
            CHECK(rr.substepDroppedTicks == UINT64_C(5760000000000) &&
                      app->PendingBacklogTicks() == UINT64_C(720000000000),
                  "6B.3 Tick(0) drops 40ms substep excess and leaves 5ms");
            CHECK(fabs(app->DroppedBacklogSeconds() - 0.065) == 0.0, "6B.3 total dropped 25ms + 40ms = 65ms");
            CHECK(checkConservation(*app, rr), "6B.3 conservation on Tick(0) recovery");
            app->Shutdown();
            ++outCases;
        }

        // 6C.1: Render failure AFTER 3 fixed steps succeed -> 3 steps stay committed, no rollback, Last skipped,
        //       recovery Tick(0) redraws without re-running simulation!
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.250, .maxSubSteps = 4, .headless = false};
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            WorldHarness w{};
            w.app = app.Get();
            w.failInRender = true;
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "6C.1 setup");
            CHECK(app->AddPlugin(OwnPlugin<OwnerWorldPlugin>(alloc, w)).IsOk(), "6C.1 owner");
            CHECK(app->Initialize().IsOk(), "6C.1 init");

            Result<void> res = app->Tick(0.030);
            CHECK(!res && res.Code() == ErrorCode::DeviceLost, "6C.1 Render error returned");
            const FrameReport rf = app->LastFrameReport();
            CHECK(app->CurrentTick() == 3 && w.committedWorldTick == 3 && w.commitCalls == 3 && w.rollbackCalls == 0,
                  "6C.1 all 3 fixed steps remain committed on Render failure");
            CHECK(rf.committedSteps == 3 && rf.hasError && rf.failedStage == Stage::Render &&
                      rf.failedAttemptTick == 3 && rf.firstError.code == ErrorCode::DeviceLost,
                  "6C.1 FrameReport blames Stage::Render while preserving committedSteps=3");
            CHECK(w.updateCalls == 1 && w.extractCalls == 1 && w.renderCalls == 1 && w.lastCalls == 0,
                  "6C.1 Last skipped on Render failure");

            w.failInRender = false;
            CHECK(app->Tick(0.0).IsOk(), "6C.1 recovery redraw Tick(0) succeeds");
            CHECK(app->CurrentTick() == 3 && w.commitCalls == 3 && w.renderCalls == 2 && w.lastCalls == 1,
                  "6C.1 recovery redraws committed snapshot without re-simulating");
            app->Shutdown();
            ++outCases;
        }

        // 6C.2: Mid-step Shutdown() during step 2 PostUpdate rolls back step 2 and preserves step 1 commit & accumulator
        {
            pal::HeadlessHost host;
            pal::PlatformHostServices hs = host.Services();
            hs.memory = &alloc;
            EngineConfig cfg{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.250, .maxSubSteps = 4, .headless = true};
            Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
            WorldHarness w{};
            w.app = app.Get();
            w.failAtAttemptTick = 2;
            w.failStage = Stage::PostUpdate;
            w.shutdownAtAttemptTick = true;
            CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "6C.2 setup");
            CHECK(app->AddPlugin(OwnPlugin<OwnerWorldPlugin>(alloc, w)).IsOk(), "6C.2 owner");
            CHECK(app->Initialize().IsOk(), "6C.2 init");

            Result<void> res = app->Tick(0.030);
            CHECK(!res && res.Code() == ErrorCode::Canceled, "6C.2 mid-step Shutdown returns Canceled");
            const FrameReport rf = app->LastFrameReport();
            CHECK(app->CurrentTick() == 1 && w.committedWorldTick == 1 && w.commitCalls == 1 && w.rollbackCalls == 1 &&
                      w.lastRollbackTick == 1 && w.lastRollbackStage == Stage::PostUpdate &&
                      w.lastRollbackCode == ErrorCode::Canceled,
                  "6C.2 step 1 committed, step 2 rolled back on mid-step Shutdown");
            CHECK(app->PendingBacklogTicks() == UINT64_C(2880000000000) && rf.committedSteps == 1,
                  "6C.2 step 2 time not deducted on mid-step Shutdown");
            app->Shutdown();
            CHECK(app->Stopped(), "6C.2 post-frame Shutdown completes cleanly");
            ++outCases;
        }
    }

    // 6D. Pause clears remainder without drop, background resume (revision change without paused Tick) suppresses
    //     first realtime frame with 0 ticks & 0 drop, StepFixedTicks(n) ignores maxSubSteps and does not borrow backlog.
    {
        pal::HeadlessHost host;
        pal::PlatformHostServices hs = host.Services();
        hs.memory = &alloc;
        EngineConfig cfg{.fixedDeltaSeconds = 0.010, .maxFrameDelta = 0.095, .maxSubSteps = 4, .headless = true};
        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk() && app->Initialize().IsOk(), "6D setup");

        // Accumulate 5ms remainder, then pause -> clears remainder, 0 drop, StepFixedTicks paused -> 0 steps
        CHECK(app->Tick(0.005).IsOk() && app->CurrentTick() == 0 &&
                  app->PendingBacklogTicks() == UINT64_C(720000000000),
              "6D accumulate 5ms");
        host.NotifyPause(true);
        CHECK(app->Tick(0.500).IsOk() && app->CurrentTick() == 0 && app->PendingBacklogTicks() == 0 &&
                  app->DroppedBacklogSeconds() == 0.0 && app->LastFrameReport().suppressed,
              "6D pause clears remainder without catchup or drop");
        CHECK(app->StepFixedTicks(3).IsOk() && app->CurrentTick() == 0 && app->LastFrameReport().suppressed,
              "6D StepFixedTicks suppressed while paused");
        host.NotifyPause(false);
        CHECK(app->Tick(3600.0).IsOk() && app->CurrentTick() == 0 && app->PendingBacklogTicks() == 0 &&
                  app->DroppedBacklogSeconds() == 0.0 && app->LastFrameReport().suppressed,
              "6D first realtime Tick after unpause resets baseline (0 steps, 0 drop)");
        CHECK(app->Tick(0.015).IsOk() && app->CurrentTick() == 1 &&
                  app->PendingBacklogTicks() == UINT64_C(720000000000),
              "6D next realtime Tick resumes cleanly with 5ms remainder");

        // Background pause+resume between two realtime frames (no paused Tick in between -> revision changed!)
        host.NotifyPause(true);
        host.NotifyPause(false);
        CHECK(app->Tick(5.0).IsOk() && app->CurrentTick() == 1 && app->PendingBacklogTicks() == 0 &&
                  app->DroppedBacklogSeconds() == 0.0 && app->LastFrameReport().suppressed,
              "6D background revision jump suppresses catchup & drop on first realtime frame");
        CHECK(app->Tick(0.015).IsOk() && app->CurrentTick() == 2 &&
                  app->PendingBacklogTicks() == UINT64_C(720000000000),
              "6D post-background next frame advances 1 step and keeps 5ms");

        // StepFixedTicks(7) ignores maxSubSteps=4 AND does NOT borrow the 5ms realtime accumulator!
        CHECK(app->StepFixedTicks(7).IsOk() && app->CurrentTick() == 9 &&
                  app->LastFrameReport().committedSteps == 7 &&
                  app->PendingBacklogTicks() == UINT64_C(720000000000) && app->DroppedBacklogSeconds() == 0.0,
              "6D StepFixedTicks(7) ignores maxSubSteps and leaves realtime backlog untouched");
        CHECK(app->Tick(0.005).IsOk() && app->CurrentTick() == 10 && app->PendingBacklogTicks() == 0,
              "6D realtime backlog still intact after StepFixedTicks");

        // StepFixedTicks(3) failing on step 2 -> commits 1 step, retry remaining StepFixedTicks(2) reaches 3 cleanly
        {
            struct ExactFailState {
                EngineApp* app = nullptr;
                uint64_t failTick = 2;
                uint32_t commits = 0;
                uint32_t rollbacks = 0;
                bool shutdownOnRollback = false;
                bool shutdownDeferred = false;
            };
            class ExactFailPlugin final : public IPlugin {
            public:
                explicit ExactFailPlugin(ExactFailState& s) noexcept : m_s(s) {}
                StringView Name() const override { return "ExactFail"; }
                Result<void> Build(PluginContext& ctx) override {
                    Result<void> r = ctx.RegisterFixedSystem(
                        FixedPhase::Decision, "EF_Dec",
                        {[](void* p, float) {
                             auto* s = static_cast<ExactFailState*>(p);
                             if (s->failTick != 0 && s->app->CurrentTick() == s->failTick) {
                                 s->app->AbortFrame(Error{ErrorCode::IOError, "Test", "exact-step-fail", 2});
                             }
                         },
                         &m_s});
                    if (!r) {
                        return r;
                    }
                    return ctx.RegisterFixedStepCommit(
                        {[](void* p, uint64_t) { ++static_cast<ExactFailState*>(p)->commits; }, &m_s},
                        {[](void* p, uint64_t committed, Stage, Error) {
                             auto* s = static_cast<ExactFailState*>(p);
                             ++s->rollbacks;
                             if (s->shutdownOnRollback) {
                                 s->app->Shutdown();
                                 s->app->AbortFrame(Error{ErrorCode::InternalError, "Test", "rollback-ignored"});
                                 s->shutdownDeferred = s->app->Published() && s->app->InCommitBoundary() &&
                                                       s->app->CurrentTick() == committed &&
                                                       s->app->CommittedTick() == committed;
                             }
                         },
                         &m_s});
                }

            private:
                ExactFailState& m_s;
            };
            pal::HeadlessHost ehost;
            pal::PlatformHostServices ehs = ehost.Services();
            ehs.memory = &alloc;
            Unique<EngineApp> eapp = MakeUnique<EngineApp>(alloc.Context(), cfg);
            ExactFailState es{eapp.Get(), 2, 0, 0};
            CHECK(static_cast<bool>(eapp) && eapp->Inject(ehs).IsOk(), "6D exact-fail setup");
            CHECK(eapp->AddPlugin(OwnPlugin<ExactFailPlugin>(alloc, es)).IsOk(), "6D exact-fail plugin");
            CHECK(eapp->Initialize().IsOk(), "6D exact-fail init");
            Result<void> rFail = eapp->StepFixedTicks(3);
            CHECK(!rFail && rFail.Code() == ErrorCode::IOError && eapp->CurrentTick() == 1 && es.commits == 1 &&
                      es.rollbacks == 1 && eapp->LastFrameReport().committedSteps == 1,
                  "6D StepFixedTicks(3) step-2 fail commits 1 and rolls back step 2");
            es.failTick = 0;
            CHECK(eapp->StepFixedTicks(2).IsOk() && eapp->CurrentTick() == 3 && es.commits == 3,
                  "6D retry remaining StepFixedTicks(2) reaches exact 3 ticks");
            es.failTick = 5;
            es.shutdownOnRollback = true;
            const uint64_t beforeRollback = alloc.TotalAllocs();
            const Result<void> interrupted = eapp->Tick(0.030);
            CHECK(interrupted.Code() == ErrorCode::IOError && interrupted.GetError().position == 2 &&
                      es.shutdownDeferred && !eapp->Published() && !eapp->InCommitBoundary() &&
                      es.commits == 4 && es.rollbacks == 2 && alloc.TotalAllocs() == beforeRollback,
                  "6D shutdown on rollback preserves original error and committed prefix without allocating");
            CHECK(eapp->LastFrameReport().failedAttemptTick == 5 && eapp->LastFrameReport().committedSteps == 1 &&
                      eapp->PendingBacklogTicks() == 2 * eapp->FixedStepTicks(),
                  "6D interrupted step retains unconsumed time");
            eapp->Shutdown();
            CHECK(eapp->Stopped() && eapp->CurrentTick() == 4 && eapp->CommittedTick() == 4 &&
                      eapp->LastFrameReport().endTick == 4,
                  "6D post-shutdown diagnostics keep committed tick in sync with frame report");
            CHECK(eapp->Initialize().IsOk() && eapp->CommittedTick() == 0 && eapp->CurrentTick() == 0 &&
                      eapp->PendingBacklogTicks() == 0 && eapp->StepFixedTicks(1).IsOk() &&
                      eapp->CommittedTick() == 1 && es.commits == 5 && es.rollbacks == 2,
                  "6D restart clears previous prefix and executes a fresh step");
            eapp->Shutdown();
        }

        // RegisterFixedStepCommit & RegisterStageSystem capacity guard when EffectScope is full (64/64):
        // returns OutOfCapacity with ZERO heap allocation and preserves existing bindings!
        {
            class FullScopeCommitPlugin final : public IPlugin {
            public:
                explicit FullScopeCommitPlugin(TrackedAllocator& a, bool* verified) noexcept
                    : m_alloc(a), m_verified(verified) {}
                StringView Name() const override { return "FullScopeCommit"; }
                Result<void> Build(PluginContext& ctx) override {
                    for (unsigned i = 0; i < EffectScope::kDefaultCapacity; ++i) {
                        Result<void> t = ctx.Scope().Track({[](void*) {}, nullptr});
                        if (!t) {
                            return t;
                        }
                    }
                    const uint64_t allocsBefore = m_alloc.TotalAllocs();
                    Result<void> rStage =
                        ctx.RegisterStageSystem(Stage::First, "OverflowStage", {[](void*, float) {}, nullptr});
                    Result<void> rCommit = ctx.RegisterFixedStepCommit({[](void*, uint64_t) {}, nullptr});
                    const uint64_t allocsAfter = m_alloc.TotalAllocs();
                    if (!rStage && rStage.Code() == ErrorCode::OutOfCapacity && !rCommit &&
                        rCommit.Code() == ErrorCode::OutOfCapacity && allocsBefore == allocsAfter) {
                        *m_verified = true;
                        return {};
                    }
                    return Error{ErrorCode::InternalError, "HardenKernel", "expected zero-alloc full-scope rejection"};
                }

            private:
                TrackedAllocator& m_alloc;
                bool* m_verified = nullptr;
            };
            pal::HeadlessHost fhost;
            pal::PlatformHostServices fhs = fhost.Services();
            fhs.memory = &alloc;
            Unique<EngineApp> fapp = MakeUnique<EngineApp>(alloc.Context(), cfg);
            bool verified = false;
            CHECK(static_cast<bool>(fapp) && fapp->Inject(fhs).IsOk(), "6D full-scope setup");
            CHECK(fapp->AddPlugin(OwnPlugin<FullScopeCommitPlugin>(alloc, alloc, &verified)).IsOk(),
                  "6D full-scope plugin");
            CHECK(fapp->Initialize().IsOk() && verified && fapp->Effects() == EffectScope::kDefaultCapacity,
                  "6D full-scope RegisterStageSystem & RegisterFixedStepCommit reject with OutOfCapacity and 0 allocs");
            fapp->Shutdown();
            CHECK(fapp->Stopped() && fapp->Effects() == 0, "6D full-scope Shutdown clean");
        }

        // 6E. onCommit tick-number, zero-alloc, and deferred-Shutdown boundary verification
        {
            struct CommitBoundaryState {
                EngineApp* app = nullptr;
                TrackedAllocator* alloc = nullptr;
                uint64_t firstAttemptTick = 0;
                uint64_t firstCommittedTick = 999;
                uint64_t commitArgTick = 0;
                uint64_t commitCurrentTick = 0;
                uint64_t commitCommittedTick = 0;
                bool commitInBoundary = false;
                bool publishedDuringCommit = false;
                bool publishedAfterShutdownInCommit = false;
                uint64_t allocsInCommit = 0;
                uint32_t commitCalls = 0;
                uint32_t rollbackCalls = 0;
                uint32_t updateCalls = 0;
                bool triggerShutdownInCommit = false;
            };
            class CommitBoundaryPlugin final : public IPlugin {
            public:
                explicit CommitBoundaryPlugin(CommitBoundaryState& s) noexcept : m_s(s) {}
                StringView Name() const override { return "CommitBoundary"; }
                Result<void> Build(PluginContext& ctx) override {
                    Result<void> r = ctx.RegisterStageSystem(
                        Stage::First, "CB_First",
                        {[](void* p, float) {
                             auto* s = static_cast<CommitBoundaryState*>(p);
                             s->firstAttemptTick = s->app->CurrentTick();
                             s->firstCommittedTick = s->app->CommittedTick();
                         },
                         &m_s});
                    if (!r) {
                        return r;
                    }
                    r = ctx.RegisterStageSystem(
                        Stage::Update, "CB_Update",
                        {[](void* p, float) { ++static_cast<CommitBoundaryState*>(p)->updateCalls; }, &m_s});
                    if (!r) {
                        return r;
                    }
                    return ctx.RegisterFixedStepCommit(
                        {[](void* p, uint64_t committedTick) {
                             auto* s = static_cast<CommitBoundaryState*>(p);
                             const uint64_t a0 = s->alloc->TotalAllocs();
                             ++s->commitCalls;
                             s->commitArgTick = committedTick;
                             s->commitCurrentTick = s->app->CurrentTick();
                             s->commitCommittedTick = s->app->CommittedTick();
                             s->commitInBoundary = s->app->InCommitBoundary();
                             s->publishedDuringCommit = s->app->Published();
                             // AbortFrame inside onCommit is strictly ignored (infallible boundary)
                             s->app->AbortFrame(Error{ErrorCode::InternalError, "Test", "commit-ignored"});
                             if (s->triggerShutdownInCommit) {
                                 // Shutdown inside onCommit is deferred until onCommit returns atomically
                                 s->app->Shutdown();
                                 s->publishedAfterShutdownInCommit = s->app->Published();
                             }
                             s->allocsInCommit += (s->alloc->TotalAllocs() - a0);
                         },
                         &m_s},
                        {[](void* p, uint64_t, Stage, Error) { ++static_cast<CommitBoundaryState*>(p)->rollbackCalls; },
                         &m_s});
                }

            private:
                CommitBoundaryState& m_s;
            };

            pal::HeadlessHost cbHost;
            pal::PlatformHostServices cbHs = cbHost.Services();
            cbHs.memory = &alloc;
            Unique<EngineApp> cbApp = MakeUnique<EngineApp>(alloc.Context(), cfg);
            CommitBoundaryState cs{cbApp.Get(), &alloc};
            CHECK(static_cast<bool>(cbApp) && cbApp->Inject(cbHs).IsOk(), "6E setup");
            CHECK(cbApp->AddPlugin(OwnPlugin<CommitBoundaryPlugin>(alloc, cs)).IsOk(), "6E plugin");
            CHECK(cbApp->Initialize().IsOk(), "6E init");

            // Step 1 succeeds normally: First sees attempt=1 & committed=0; onCommit sees committed=1, 0 allocs
            const uint64_t allocsBeforeTick = alloc.TotalAllocs();
            CHECK(cbApp->Tick(0.010).IsOk(), "6E normal Tick(10ms)");
            CHECK(alloc.TotalAllocs() == allocsBeforeTick && cs.allocsInCommit == 0,
                  "6E fixed step & onCommit perform 0 heap allocations");
            CHECK(cs.firstAttemptTick == 1 && cs.firstCommittedTick == 0,
                  "6E First sees attemptTick=1 while CommittedTick=0");
            CHECK(cs.commitCalls == 1 && cs.rollbackCalls == 0 && cs.commitArgTick == 1 &&
                      cs.commitCurrentTick == 1 && cs.commitCommittedTick == 1 && cs.commitInBoundary &&
                      cs.publishedDuringCommit && !cbApp->InCommitBoundary() && cbApp->CommittedTick() == 1 &&
                      cs.updateCalls == 1,
                  "6E onCommit finalized committedTick=1 cleanly");

            // Step 2 of 2 requests Shutdown inside onCommit: tick 2 finishes atomically, step 3 & Update skipped!
            cs.triggerShutdownInCommit = true;
            Result<void> shutRes = cbApp->Tick(0.020);
            CHECK(!shutRes && shutRes.Code() == ErrorCode::Canceled, "6E deferred Shutdown in onCommit returns Canceled");
            CHECK(cs.publishedAfterShutdownInCommit,
                  "6E Published() stays true inside onCommit until commit boundary completes");
            CHECK(!cbApp->Published() && !cbApp->InCommitBoundary(), "6E Shutdown applied right after onCommit");
            CHECK(cbApp->CurrentTick() == 2 && cbApp->CommittedTick() == 2 && cs.commitCalls == 2 &&
                      cs.rollbackCalls == 0 && cs.updateCalls == 1 &&
                      cbApp->LastFrameReport().committedSteps == 1 &&
                      cbApp->PendingBacklogTicks() == cbApp->FixedStepTicks(),
                  "6E tick 2 remains committed with 0 rollback and remaining 10ms untouched");
            cbApp->Shutdown();
            CHECK(cbApp->Stopped(), "6E post-frame Shutdown completes cleanly");
            h.MixU64(0x6E01u);
        }

        // 6F. onSeal rejection/commit boundary, tick-clamp extremes, re-entrant Tick/StepFixedTicks guards,
        //     and standalone inline-fallback ServiceRegistry capacity & lock guards.
        {
            struct SealState {
                EngineApp* app = nullptr;
                uint64_t rejectAtTick = 0;
                bool shutdownOnSeal = false;
                bool postSawAttempt = false;
                bool sealInCommitBoundary = false;
                uint32_t sealCalls = 0;
                uint32_t commitCalls = 0;
                uint32_t rollbackCalls = 0;
                uint64_t lastRollbackTick = 999;
                ErrorCode lastRollbackCode = ErrorCode::Ok;
                bool reentrantTickBlocked = false;
                bool reentrantStepBlocked = false;
                bool testReentrant = false;
            };
            class SealPlugin final : public IPlugin {
            public:
                explicit SealPlugin(SealState& s) noexcept : m_s(s) {}
                StringView Name() const override { return "SealBoundary"; }
                Result<void> Build(PluginContext& ctx) override {
                    Result<void> r = ctx.RegisterStageSystem(
                        Stage::PostUpdate, "Seal_Post",
                        {[](void* p, float) {
                             auto* s = static_cast<SealState*>(p);
                             s->postSawAttempt = true;
                             if (s->testReentrant) {
                                 s->testReentrant = false;
                                 Result<void> rt = s->app->Tick(0.010);
                                 Result<void> rs = s->app->StepFixedTicks(1);
                                 s->reentrantTickBlocked = (!rt && rt.Code() == ErrorCode::InvalidState);
                                 s->reentrantStepBlocked = (!rs && rs.Code() == ErrorCode::InvalidState);
                             }
                         },
                         &m_s});
                    if (!r) {
                        return r;
                    }
                    return ctx.RegisterFixedStepCommit(
                        {[](void* p, uint64_t) { ++static_cast<SealState*>(p)->commitCalls; }, &m_s},
                        {[](void* p, uint64_t committed, Stage, Error err) {
                             auto* s = static_cast<SealState*>(p);
                             ++s->rollbackCalls;
                             s->lastRollbackTick = committed;
                             s->lastRollbackCode = err.code;
                         },
                         &m_s},
                        {[](void* p, uint64_t attemptTick) -> Result<void> {
                             auto* s = static_cast<SealState*>(p);
                             ++s->sealCalls;
                             s->sealInCommitBoundary = s->app->InCommitBoundary();
                             if (s->shutdownOnSeal) {
                                 s->app->Shutdown();
                             }
                             if (s->rejectAtTick != 0 && attemptTick == s->rejectAtTick) {
                                 return Error{ErrorCode::VersionMismatch, "SealTest", "seal-refused", 55u};
                             }
                             return {};
                         },
                         &m_s});
                }

            private:
                SealState& m_s;
            };

            pal::HeadlessHost shost;
            pal::PlatformHostServices shs = shost.Services();
            shs.memory = &alloc;
            Unique<EngineApp> sapp = MakeUnique<EngineApp>(alloc.Context(), cfg);
            SealState ss{sapp.Get()};
            CHECK(static_cast<bool>(sapp) && sapp->Inject(shs).IsOk(), "6F seal setup");
            CHECK(sapp->AddPlugin(OwnPlugin<SealPlugin>(alloc, ss)).IsOk(), "6F seal plugin");

            // Tick & StepFixedTicks while Stopped (before Initialize) fail closed with InvalidState.
            CHECK(sapp->Tick(0.010).Code() == ErrorCode::InvalidState &&
                      sapp->StepFixedTicks(1).Code() == ErrorCode::InvalidState,
                  "6F Tick/StepFixedTicks before Initialize rejected InvalidState");

            CHECK(sapp->Initialize().IsOk(), "6F seal init");
            const uint64_t tok1 = sapp->Token();

            // Step 2 rejected by onSeal during a 3-step (30ms) Tick: step 1 commits, step 2 rolls back with sealRejected=true,
            // accumulator retains 20ms, failedRegistration == 0, and Tick(0.0) recovers remaining 2 steps!
            ss.rejectAtTick = 2;
            ss.testReentrant = true;
            const Result<void> sealFail = sapp->Tick(0.030);
            CHECK(!sealFail && sealFail.Code() == ErrorCode::VersionMismatch && sealFail.GetError().position == 55u,
                  "6F onSeal refusal propagates exact error");
            const FrameReport srep = sapp->LastFrameReport();
            CHECK(srep.sealRejected && srep.hasError && srep.committedSteps == 1 && srep.failedAttemptTick == 2 &&
                      srep.failedRegistration == 0 && srep.firstError.code == ErrorCode::VersionMismatch,
                  "6F FrameReport records sealRejected=true, failedRegistration=0, committedSteps=1");
            CHECK(ss.postSawAttempt && ss.sealInCommitBoundary && ss.sealCalls == 2 && ss.commitCalls == 1 &&
                      ss.rollbackCalls == 1 && ss.lastRollbackTick == 1 &&
                      ss.lastRollbackCode == ErrorCode::VersionMismatch,
                  "6F onSeal ran inside commit boundary after PostUpdate and triggered onRollback");
            CHECK(ss.reentrantTickBlocked && ss.reentrantStepBlocked,
                  "6F re-entrant Tick and StepFixedTicks rejected InvalidState without corrupting frame");
            CHECK(sapp->CurrentTick() == 1 && sapp->CommittedTick() == 1 &&
                      sapp->PendingBacklogTicks() == 2u * sapp->FixedStepTicks(),
                  "6F onSeal rejection did not deduct step 2 accumulator time");

            // Clear seal fault and drain remaining 20ms via Tick(0.0).
            ss.rejectAtTick = 0;
            CHECK(sapp->Tick(0.0).IsOk() && !sapp->LastFrameReport().sealRejected && sapp->CurrentTick() == 3 &&
                      sapp->CommittedTick() == 3 && ss.commitCalls == 3 && sapp->PendingBacklogTicks() == 0,
                  "6F recovery Tick(0.0) commits steps 2 and 3 cleanly");

            // Tick clamp extremes: exact maxFrameDelta (0 drop), 86400.0 (exact tick drop), 86400.5 & 1e100 (overflow drop), -0.0 & -1e300 (0 steps, 0 drop).
            CHECK(sapp->Tick(-0.0).IsOk() && sapp->Tick(-1e300).IsOk() && sapp->CurrentTick() == 3 &&
                      sapp->DroppedBacklogSeconds() == 0.0,
                  "6F negative/zero extreme deltas produce 0 steps and 0 drop");
            CHECK(sapp->Tick(cfg.maxFrameDelta).IsOk() && sapp->LastFrameReport().clampDroppedTicks == 0,
                  "6F exact maxFrameDelta has 0 clamp drop");
            // 86400.0s (kMaxExactDeltaSeconds) clamps via integer ticks (droppedOverflowSeconds == 0).
            CHECK(sapp->Tick(86400.0).IsOk() && sapp->LastFrameReport().clampDroppedTicks > 0 &&
                      sapp->LastFrameReport().droppedOverflowSeconds == 0.0,
                  "6F exact 86400.0s clamps via exact ticks");
            // 86400.5s (> kMaxExactDeltaSeconds) routes excess to droppedOverflowSeconds.
            CHECK(sapp->Tick(86400.5).IsOk() && sapp->LastFrameReport().droppedOverflowSeconds > 86399.0 &&
                      sapp->LastFrameReport().clampDroppedTicks == 0,
                  "6F >86400s routes excess to droppedOverflowSeconds");
            // Huge finite 1e100s clamps safely without overflow or NaN.
            CHECK(sapp->Tick(1e100).IsOk() && isfinite(sapp->DroppedBacklogSeconds()) &&
                      sapp->LastFrameReport().droppedOverflowSeconds > 1e99,
                  "6F huge finite 1e100s clamps safely");

            // Deferred Shutdown inside onSeal when onSeal returns Ok: step completes atomically, then Shutdown applies.
            ss.shutdownOnSeal = true;
            const uint64_t tickBeforeSealShut = sapp->CurrentTick();
            const Result<void> sealShutRes = sapp->Tick(0.020);
            CHECK(!sealShutRes && sealShutRes.Code() == ErrorCode::Canceled && !sapp->Published() &&
                      sapp->CurrentTick() == tickBeforeSealShut + 1 &&
                      sapp->CommittedTick() == tickBeforeSealShut + 1,
                  "6F deferred Shutdown inside onSeal commits step atomically then halts");
            sapp->Shutdown();
            CHECK(sapp->Stopped(), "6F Shutdown completes cleanly");

            // Lifecycle reset verification: Initialize clears dropped backlog, ticks, alpha, and advances Token().
            CHECK(sapp->Initialize().IsOk() && sapp->Token() > tok1 && !sapp->TryEnter(tok1) &&
                      sapp->CurrentTick() == 0 && sapp->CommittedTick() == 0 && sapp->PendingBacklogTicks() == 0 &&
                      sapp->DroppedBacklogSeconds() == 0.0 && sapp->InterpolationAlpha() == 0.0f,
                  "6F Shutdown->Initialize resets all clocks/backlogs and invalidates old Token");
            sapp->Shutdown();
            CHECK(sapp->Stopped(), "6F final Shutdown");

            // Standalone ServiceRegistry inline-fallback capacity (8 slots), Erase reuse, and SetAllocator/Release guards.
            {
                ServiceRegistry inlineReg;
                EffectScope inlineScope;
                ServiceBank inlineBank;
                CHECK(!inlineReg.HasInjectedAllocator() && inlineReg.Count() == 0, "6F inline registry starts empty");
                for (unsigned i = 0; i < ServiceRegistry::kInlineFallbackCapacity; ++i) {
                    CHECK(kServiceOps[i].registerFn(inlineReg, inlineBank, inlineScope, i).IsOk(),
                          "6F inline register 0..7");
                }
                CHECK(inlineReg.Count() == ServiceRegistry::kInlineFallbackCapacity, "6F inline count == 8");
                CHECK(kServiceOps[8].registerFn(inlineReg, inlineBank, inlineScope, 8).Code() ==
                          ErrorCode::OutOfCapacity,
                      "6F 9th inline service rejected OutOfCapacity");
                // SetAllocator refused while non-empty; Erase frees slot so 9th succeeds.
                CHECK(!inlineReg.SetAllocator(alloc.Context()), "6F SetAllocator refused while non-empty");
                CHECK(kServiceOps[0].eraseFn(inlineReg) && inlineReg.Count() == 7, "6F inline Erase frees slot");
                CHECK(kServiceOps[8].registerFn(inlineReg, inlineBank, inlineScope, 8).IsOk() &&
                          inlineReg.Count() == 8,
                      "6F 9th inline service succeeds after Erase");
                inlineReg.LockForRuntime();
                CHECK(kServiceOps[1].findAndVerifyFn(inlineReg, 1) == false && !kServiceOps[1].eraseFn(inlineReg),
                      "6F locked inline registry blocks Find and Erase");
                inlineReg.UnlockForShutdown();
                inlineScope.DisposeAll();
                CHECK(inlineReg.Count() == 0 && inlineReg.SetAllocator(alloc.Context()),
                      "6F DisposeAll empties inline registry and allows SetAllocator");
                inlineReg.Release();
            }
            h.MixU64(0x6F01u);
        }

        app->Shutdown();
        CHECK(app->Stopped(), "6D Shutdown");
        h.MixU64(app->CurrentTick());
        ++outCases;
    }

    outHash = h.value;
    return true;
}

// ============================================================================
// Suite 7: HITSTOP_AND_FRAME_TIMING (Wave 11 C04)
//   7A. KernelTimeScaleController standalone: bounds, fail-closed NaN/Inf/neg,
//       ExtendMax / AccumulateClamped / Replace policies, safe capping, zero-alloc.
//   7B. EngineApp slow-motion (0.5x, 0.25x, 0.0x) & fast-forward (2.0x, 4.0x).
//   7C. EngineApp hitstop freeze, unscaled UI/camera-shake dt continuity,
//       spike-free resume (exact, non-multiple, mid-frame trigger, pause interaction).
//   7D. FrameTimingRing 120-frame exact percentiles, wraparound, order-invariance,
//       live EngineApp recording, and strictly zero heap allocations.
// ============================================================================
bool RunSuiteHitstopAndFrameTiming(TrackedAllocator& alloc, uint64_t& outHash, uint32_t& outCases) {
    Hasher h;
    outCases = 0;

    const double kNan = std::numeric_limits<double>::quiet_NaN();
    const double kInf = std::numeric_limits<double>::infinity();
    const double kNegInf = -std::numeric_limits<double>::infinity();

    // 7A. KernelTimeScaleController standalone contracts & fail-closed validation
    {
        const uint64_t allocsBefore = alloc.TotalAllocs();
        KernelTimeScaleController ctrl;
        CHECK(ctrl.TimeScale() == 1.0 && !ctrl.IsHitstopActive() && ctrl.HitstopRemainingTicks() == 0 &&
                  ctrl.HitstopRemainingSeconds() == 0.0 &&
                  fabs(ctrl.MaxHitstopSeconds() - KernelTimeScaleController::kDefaultMaxHitstopSeconds) < 1e-12,
              "7A default controller state");

        // Valid timeScale boundaries [0.0, 4.0] including -0.0 normalization
        CHECK(ctrl.SetTimeScale(0.0).IsOk() && ctrl.TimeScale() == 0.0, "7A SetTimeScale(0.0)");
        CHECK(ctrl.SetTimeScale(-0.0).IsOk() && ctrl.TimeScale() == 0.0 && !signbit(ctrl.TimeScale()),
              "7A SetTimeScale(-0.0) normalized to +0.0");
        CHECK(ctrl.SetTimeScale(0.25).IsOk() && ctrl.TimeScale() == 0.25, "7A SetTimeScale(0.25)");
        CHECK(ctrl.SetTimeScale(4.0).IsOk() && ctrl.TimeScale() == 4.0, "7A SetTimeScale(4.0)");
        CHECK(ctrl.SetTimeScale(1.5).IsOk() && ctrl.TimeScale() == 1.5, "7A SetTimeScale(1.5)");

        // Fail-closed timeScale rejections must preserve prior valid value (1.5)
        CHECK(ctrl.SetTimeScale(kNan).Code() == ErrorCode::InvalidArgument && ctrl.TimeScale() == 1.5,
              "7A reject NaN timeScale");
        CHECK(ctrl.SetTimeScale(kInf).Code() == ErrorCode::InvalidArgument && ctrl.TimeScale() == 1.5,
              "7A reject +Inf timeScale");
        CHECK(ctrl.SetTimeScale(kNegInf).Code() == ErrorCode::InvalidArgument && ctrl.TimeScale() == 1.5,
              "7A reject -Inf timeScale");
        CHECK(ctrl.SetTimeScale(-0.0001).Code() == ErrorCode::InvalidArgument && ctrl.TimeScale() == 1.5,
              "7A reject negative timeScale");
        CHECK(ctrl.SetTimeScale(4.0001).Code() == ErrorCode::InvalidArgument && ctrl.TimeScale() == 1.5,
              "7A reject >4.0 timeScale");

        // Fail-closed SetMaxHitstopSeconds
        CHECK(ctrl.SetMaxHitstopSeconds(kNan).Code() == ErrorCode::InvalidArgument, "7A reject NaN max hitstop");
        CHECK(ctrl.SetMaxHitstopSeconds(kInf).Code() == ErrorCode::InvalidArgument, "7A reject +Inf max hitstop");
        CHECK(ctrl.SetMaxHitstopSeconds(0.0).Code() == ErrorCode::InvalidArgument, "7A reject 0 max hitstop");
        CHECK(ctrl.SetMaxHitstopSeconds(-1.0).Code() == ErrorCode::InvalidArgument, "7A reject neg max hitstop");
        CHECK(ctrl.SetMaxHitstopSeconds(60.001).Code() == ErrorCode::InvalidArgument, "7A reject >60s max hitstop");
        CHECK(ctrl.SetMaxHitstopSeconds(0.5).IsOk() && fabs(ctrl.MaxHitstopSeconds() - 0.5) < 1e-12,
              "7A SetMaxHitstopSeconds(0.5)");

        // Fail-closed TriggerHitstop
        CHECK(ctrl.TriggerHitstop(kNan).Code() == ErrorCode::InvalidArgument && !ctrl.IsHitstopActive(),
              "7A reject NaN hitstop");
        CHECK(ctrl.TriggerHitstop(kInf).Code() == ErrorCode::InvalidArgument && !ctrl.IsHitstopActive(),
              "7A reject +Inf hitstop");
        CHECK(ctrl.TriggerHitstop(kNegInf).Code() == ErrorCode::InvalidArgument && !ctrl.IsHitstopActive(),
              "7A reject -Inf hitstop");
        CHECK(ctrl.TriggerHitstop(-0.01).Code() == ErrorCode::InvalidArgument && !ctrl.IsHitstopActive(),
              "7A reject neg hitstop");
        CHECK(ctrl.TriggerHitstop(0.1, static_cast<HitstopPolicy>(99)).Code() == ErrorCode::InvalidArgument &&
                  !ctrl.IsHitstopActive(),
              "7A reject invalid hitstop policy");

        // ExtendMax policy
        CHECK(ctrl.TriggerHitstop(0.10, HitstopPolicy::ExtendMax).IsOk() && ctrl.IsHitstopActive() &&
                  fabs(ctrl.HitstopRemainingSeconds() - 0.10) < 1e-12,
              "7A ExtendMax 0.10");
        CHECK(ctrl.TriggerHitstop(0.05, HitstopPolicy::ExtendMax).IsOk() &&
                  fabs(ctrl.HitstopRemainingSeconds() - 0.10) < 1e-12,
              "7A ExtendMax ignores shorter 0.05");
        CHECK(ctrl.TriggerHitstop(0.20, HitstopPolicy::ExtendMax).IsOk() &&
                  fabs(ctrl.HitstopRemainingSeconds() - 0.20) < 1e-12,
              "7A ExtendMax extends to 0.20");

        // AccumulateClamped policy (with safe cap at 0.50s and huge finite input 1e300)
        CHECK(ctrl.TriggerHitstop(0.15, HitstopPolicy::AccumulateClamped).IsOk() &&
                  fabs(ctrl.HitstopRemainingSeconds() - 0.35) < 1e-12,
              "7A AccumulateClamped 0.20 + 0.15 = 0.35");
        CHECK(ctrl.TriggerHitstop(1e300, HitstopPolicy::AccumulateClamped).IsOk() &&
                  fabs(ctrl.HitstopRemainingSeconds() - 0.50) < 1e-12,
              "7A AccumulateClamped safely capped at maxHitstopSeconds without overflow");

        // Reducing max hitstop clamps active remaining time
        CHECK(ctrl.SetMaxHitstopSeconds(0.25).IsOk() && fabs(ctrl.HitstopRemainingSeconds() - 0.25) < 1e-12,
              "7A SetMaxHitstopSeconds clamps active hitstop");

        // Replace policy (including 0.0 clear)
        CHECK(ctrl.TriggerHitstop(0.08, HitstopPolicy::Replace).IsOk() &&
                  fabs(ctrl.HitstopRemainingSeconds() - 0.08) < 1e-12,
              "7A Replace shortens to 0.08");
        CHECK(ctrl.TriggerHitstop(0.0, HitstopPolicy::Replace).IsOk() && !ctrl.IsHitstopActive() &&
                  ctrl.HitstopRemainingTicks() == 0,
              "7A Replace(0.0) clears active hitstop");

        // Fail-closed Advance must reject bad deltas without altering state
        CHECK(ctrl.TriggerHitstop(0.10, HitstopPolicy::Replace).IsOk(), "7A arm 0.10 hitstop");
        const uint64_t remBefore = ctrl.HitstopRemainingTicks();
        CHECK(ctrl.Advance(kNan).Code() == ErrorCode::InvalidArgument && ctrl.HitstopRemainingTicks() == remBefore,
              "7A Advance rejects NaN fail-closed");
        CHECK(ctrl.Advance(kInf).Code() == ErrorCode::InvalidArgument && ctrl.HitstopRemainingTicks() == remBefore,
              "7A Advance rejects +Inf fail-closed");
        CHECK(ctrl.Advance(kNegInf).Code() == ErrorCode::InvalidArgument && ctrl.HitstopRemainingTicks() == remBefore,
              "7A Advance rejects -Inf fail-closed");
        CHECK(ctrl.Advance(-0.01).Code() == ErrorCode::InvalidArgument && ctrl.HitstopRemainingTicks() == remBefore,
              "7A Advance rejects negative fail-closed");
        CHECK(ctrl.Advance(100000.0).Code() == ErrorCode::Overflow && ctrl.HitstopRemainingTicks() == remBefore,
              "7A Advance rejects >86400s overflow fail-closed");

        // Advance through hitstop and verify exact boundary & spike-free next step
        const Result<TimeScaleStep> s1 = ctrl.Advance(0.06);
        CHECK(s1.IsOk() && s1.Value().wasHitstop && !s1.Value().hitstopJustEnded && s1.Value().scaledTicks == 0 &&
                  s1.Value().scaledDt == 0.0 && fabs(s1.Value().unscaledDt - 0.06) < 1e-12 &&
                  s1.Value().effectiveTimeScale == 0.0 && fabs(ctrl.HitstopRemainingSeconds() - 0.04) < 1e-12,
              "7A Advance mid-hitstop freezes scaledDt while preserving unscaledDt");
        const Result<TimeScaleStep> s2 = ctrl.Advance(0.06);
        CHECK(s2.IsOk() && s2.Value().wasHitstop && s2.Value().hitstopJustEnded && s2.Value().scaledTicks == 0 &&
                  s2.Value().scaledDt == 0.0 && fabs(s2.Value().unscaledDt - 0.06) < 1e-12 &&
                  !ctrl.IsHitstopActive() && ctrl.HitstopRemainingTicks() == 0,
              "7A Advance hitstop expiry frame keeps scaledDt=0 (no partial-frame spike)");
        const Result<TimeScaleStep> s3 = ctrl.Advance(0.02);
        CHECK(s3.IsOk() && !s3.Value().wasHitstop && !s3.Value().hitstopJustEnded &&
                  fabs(s3.Value().scaledDt - 0.03) < 1e-12 && fabs(s3.Value().unscaledDt - 0.02) < 1e-12 &&
                  s3.Value().effectiveTimeScale == 1.5,
              "7A Advance post-hitstop resumes cleanly at configured timeScale=1.5");

        ctrl.ClearHitstop();
        ctrl.Reset();
        CHECK(ctrl.TimeScale() == 1.0 && !ctrl.IsHitstopActive() && ctrl.HitstopTriggerCount() == 0,
              "7A Reset restores defaults");
        CHECK(alloc.TotalAllocs() == allocsBefore, "7A standalone controller performs 0 heap allocations");
        h.MixU64(0x7A01u);
        ++outCases;
    }

    // 7B & 7C. EngineApp time-scale slow-mo/fast-forward, hitstop freeze, UI continuity, spike-free resume
    {
        struct FeelHarnessState {
            EngineApp* app = nullptr;
            pal::HeadlessHost* host = nullptr;
            uint32_t fixedCalls = 0;
            uint32_t updateCalls = 0;
            uint32_t renderCalls = 0;
            float lastUpdateDt = -1.0f;
            float lastRenderDt = -1.0f;
            double accumulatedUiUnscaledDt = 0.0;
            double accumulatedVisualDt = 0.0;
            bool triggerHitstopOnNextFixed = false;
            double midFrameHitstopSec = 0.0;
            double simWorkSec = 0.0;
            double renderWorkSec = 0.0;
        };

        class FeelHarnessPlugin final : public IPlugin {
        public:
            explicit FeelHarnessPlugin(FeelHarnessState& state) noexcept : m_state(state) {}
            StringView Name() const override { return "FeelHarness"; }
            Result<void> Build(PluginContext& ctx) override {
                Result<void> r = ctx.RegisterStageSystem(
                    Stage::FixedUpdate, "FeelFixed",
                    {[](void* p, float) {
                         auto* s = static_cast<FeelHarnessState*>(p);
                         ++s->fixedCalls;
                         if (s->host && s->simWorkSec > 0.0) {
                             s->host->now += s->simWorkSec;
                         }
                         if (s->triggerHitstopOnNextFixed) {
                             s->triggerHitstopOnNextFixed = false;
                             (void)s->app->TriggerHitstop(s->midFrameHitstopSec, HitstopPolicy::Replace);
                         }
                     },
                     &m_state});
                if (!r) {
                    return r;
                }
                r = ctx.RegisterStageSystem(
                    Stage::Update, "FeelUpdate",
                    {[](void* p, float dt) {
                         auto* s = static_cast<FeelHarnessState*>(p);
                         ++s->updateCalls;
                         s->lastUpdateDt = dt;
                         const FrameTimeView ft = s->app->CurrentFrameTime();
                         s->accumulatedUiUnscaledDt += static_cast<double>(ft.uiUnscaledDt);
                         s->accumulatedVisualDt += static_cast<double>(ft.visualDt);
                     },
                     &m_state});
                if (!r) {
                    return r;
                }
                return ctx.RegisterStageSystem(
                    Stage::Render, "FeelRender",
                    {[](void* p, float dt) {
                         auto* s = static_cast<FeelHarnessState*>(p);
                         ++s->renderCalls;
                         s->lastRenderDt = dt;
                         if (s->host && s->renderWorkSec > 0.0) {
                             s->host->now += s->renderWorkSec;
                         }
                     },
                     &m_state});
            }

        private:
            FeelHarnessState& m_state;
        };

        pal::HeadlessHost host;
        pal::PlatformHostServices hs = host.Services();
        hs.memory = &alloc;
        EngineConfig cfg{};
        cfg.fixedDeltaSeconds = 0.010; // 10ms fixed step
        cfg.maxFrameDelta = 0.250;
        cfg.maxSubSteps = 4;
        cfg.headless = false;

        Unique<EngineApp> app = MakeUnique<EngineApp>(alloc.Context(), cfg);
        FeelHarnessState state{app.Get(), &host};
        CHECK(static_cast<bool>(app) && app->Inject(hs).IsOk(), "7BC setup");
        CHECK(app->AddPlugin(OwnPlugin<FeelHarnessPlugin>(alloc, state)).IsOk(), "7BC plugin");
        CHECK(app->Initialize().IsOk(), "7BC Initialize");

        const uint64_t allocsAfterInit = alloc.TotalAllocs();

        // 7B-1: Slow-motion timeScale = 0.5 -> 10 frames of 10ms produce exactly 5 fixed steps
        CHECK(app->SetTimeScale(0.5).IsOk() && app->TimeScale() == 0.5, "7B SetTimeScale(0.5)");
        for (unsigned f = 0; f < 10; ++f) {
            CHECK(app->Tick(0.010).IsOk(), "7B slow-mo 0.5x Tick");
            const FrameReport& rep = app->LastFrameReport();
            const FrameTimeView ft = app->CurrentFrameTime();
            const uint32_t expectedSteps = (f % 2u == 1u) ? 1u : 0u;
            const float expectedAlpha = (f % 2u == 1u) ? 0.0f : 0.5f;
            CHECK(rep.committedSteps == expectedSteps && !rep.wasHitstop && rep.appliedTimeScale == 0.5,
                  "7B slow-mo 0.5x step cadence");
            CHECK(fabs(ft.visualDt - 0.005f) < 1e-6f && fabs(ft.uiUnscaledDt - 0.010f) < 1e-6f &&
                      fabs(ft.interpolationAlpha - expectedAlpha) < 1e-5f && ft.timeScale == 0.5 && !ft.hitstopActive,
                  "7B slow-mo 0.5x FrameTimeView domains");
        }
        CHECK(app->CurrentTick() == 5 && state.fixedCalls == 5 && app->PendingBacklogTicks() == 0 &&
                  app->DroppedBacklogSeconds() == 0.0,
              "7B slow-mo 0.5x exact total ticks");

        // 7B-2: Slow-motion timeScale = 0.25 -> 4 frames of 10ms produce exactly 1 fixed step
        CHECK(app->SetTimeScale(0.25).IsOk(), "7B SetTimeScale(0.25)");
        for (unsigned f = 0; f < 4; ++f) {
            CHECK(app->Tick(0.010).IsOk(), "7B slow-mo 0.25x Tick");
            CHECK(app->LastFrameReport().committedSteps == (f == 3u ? 1u : 0u), "7B slow-mo 0.25x cadence");
        }
        CHECK(app->CurrentTick() == 6 && app->PendingBacklogTicks() == 0, "7B slow-mo 0.25x exact tick");

        // 7B-3: timeScale = 0.0 freezes gameplay steps while uiUnscaledDt continues flowing
        CHECK(app->SetTimeScale(0.0).IsOk(), "7B SetTimeScale(0.0)");
        state.accumulatedUiUnscaledDt = 0.0;
        for (unsigned f = 0; f < 5; ++f) {
            CHECK(app->Tick(0.016).IsOk(), "7B timeScale=0 Tick");
            const FrameTimeView ft = app->CurrentFrameTime();
            CHECK(app->LastFrameReport().committedSteps == 0 && ft.visualDt == 0.0f &&
                      fabs(ft.uiUnscaledDt - 0.016f) < 1e-6f && state.lastUpdateDt == 0.0f,
                  "7B timeScale=0 freezes gameplay while keeping uiUnscaledDt flowing");
        }
        CHECK(app->CurrentTick() == 6 && fabs(state.accumulatedUiUnscaledDt - 0.080) < 1e-5,
              "7B timeScale=0 total ticks unchanged and UI dt accumulated");

        // 7B-4: Fast-forward timeScale = 2.0 and 4.0
        CHECK(app->SetTimeScale(2.0).IsOk(), "7B SetTimeScale(2.0)");
        for (unsigned f = 0; f < 3; ++f) {
            CHECK(app->Tick(0.010).IsOk(), "7B fast-forward 2.0x Tick");
            const FrameTimeView ft = app->CurrentFrameTime();
            CHECK(app->LastFrameReport().committedSteps == 2 && fabs(ft.visualDt - 0.020f) < 1e-6f &&
                      fabs(ft.uiUnscaledDt - 0.010f) < 1e-6f,
                  "7B fast-forward 2.0x steps & FrameTimeView");
        }
        CHECK(app->CurrentTick() == 12, "7B fast-forward 2.0x total=12");

        CHECK(app->SetTimeScale(4.0).IsOk(), "7B SetTimeScale(4.0)");
        for (unsigned f = 0; f < 2; ++f) {
            CHECK(app->Tick(0.010).IsOk(), "7B fast-forward 4.0x Tick");
            const FrameTimeView ft = app->CurrentFrameTime();
            CHECK(app->LastFrameReport().committedSteps == 4 && fabs(ft.visualDt - 0.040f) < 1e-6f &&
                      fabs(ft.uiUnscaledDt - 0.010f) < 1e-6f,
                  "7B fast-forward 4.0x steps & FrameTimeView");
        }
        CHECK(app->CurrentTick() == 20, "7B fast-forward 4.0x total=20");

        // Fail-closed EngineApp::SetTimeScale & TriggerHitstop rejection
        CHECK(app->SetTimeScale(kNan).Code() == ErrorCode::InvalidArgument && app->TimeScale() == 4.0,
              "7B EngineApp reject NaN timeScale");
        CHECK(app->SetTimeScale(kInf).Code() == ErrorCode::InvalidArgument && app->TimeScale() == 4.0,
              "7B EngineApp reject Inf timeScale");
        CHECK(app->SetTimeScale(-0.5).Code() == ErrorCode::InvalidArgument && app->TimeScale() == 4.0,
              "7B EngineApp reject negative timeScale");
        CHECK(app->SetTimeScale(4.5).Code() == ErrorCode::InvalidArgument && app->TimeScale() == 4.0,
              "7B EngineApp reject >4.0 timeScale");
        CHECK(app->TriggerHitstop(kNan).Code() == ErrorCode::InvalidArgument && !app->IsHitstopActive(),
              "7B EngineApp reject NaN hitstop");
        CHECK(app->TriggerHitstop(kInf).Code() == ErrorCode::InvalidArgument && !app->IsHitstopActive(),
              "7B EngineApp reject Inf hitstop");
        CHECK(app->TriggerHitstop(-0.1).Code() == ErrorCode::InvalidArgument && !app->IsHitstopActive(),
              "7B EngineApp reject negative hitstop");

        // 7C-1: Hitstop freeze with pre-existing fractional remainder, UI dt continuity, and spike-free resume
        CHECK(app->SetTimeScale(1.0).IsOk(), "7C restore timeScale=1.0");
        CHECK(app->Tick(0.005).IsOk() && app->CurrentTick() == 20 &&
                  fabs(app->CurrentFrameTime().interpolationAlpha - 0.5f) < 1e-5f,
              "7C seed 5ms fractional accumulator (alpha=0.5)");
        const uint64_t preHitstopBacklog = app->PendingBacklogTicks();

        CHECK(app->TriggerHitstop(0.050, HitstopPolicy::ExtendMax).IsOk() && app->IsHitstopActive(),
              "7C TriggerHitstop(50ms)");
        state.accumulatedUiUnscaledDt = 0.0;
        state.accumulatedVisualDt = 0.0;
        // Drain 50ms hitstop with 3 non-multiple frames of 20ms (60ms total unscaled)
        for (unsigned f = 0; f < 3; ++f) {
            CHECK(app->Tick(0.020).IsOk(), "7C hitstop freeze Tick(20ms)");
            const FrameReport& rep = app->LastFrameReport();
            const FrameTimeView ft = app->CurrentFrameTime();
            CHECK(rep.committedSteps == 0 && rep.wasHitstop && rep.appliedTimeScale == 0.0,
                  "7C hitstop frame executes 0 steps");
            CHECK(ft.visualDt == 0.0f && state.lastUpdateDt == 0.0f && state.lastRenderDt == 0.0f &&
                      fabs(ft.uiUnscaledDt - 0.020f) < 1e-6f && ft.hitstopActive &&
                      fabs(ft.interpolationAlpha - 0.5f) < 1e-5f,
                  "7C hitstop freezes visualDt & alpha while uiUnscaledDt flows cleanly");
            CHECK(app->PendingBacklogTicks() == preHitstopBacklog && app->DroppedBacklogSeconds() == 0.0,
                  "7C hitstop does not inflate or drop accumulator");
        }
        CHECK(!app->IsHitstopActive() && app->CurrentTick() == 20 &&
                  fabs(state.accumulatedUiUnscaledDt - 0.060) < 1e-5 && state.accumulatedVisualDt == 0.0,
              "7C hitstop expired after 60ms unscaled UI time with 0 gameplay steps");

        // Resume frame: 5ms preserved remainder + 10ms new dt = 15ms -> EXACTLY 1 step (no catch-up spike!)
        CHECK(app->Tick(0.010).IsOk(), "7C post-hitstop resume Tick(10ms)");
        CHECK(app->LastFrameReport().committedSteps == 1 && !app->LastFrameReport().wasHitstop &&
                  app->CurrentTick() == 21 && app->PendingBacklogTicks() == preHitstopBacklog &&
                  fabs(app->CurrentFrameTime().visualDt - 0.010f) < 1e-6f &&
                  fabs(app->CurrentFrameTime().uiUnscaledDt - 0.010f) < 1e-6f &&
                  !app->CurrentFrameTime().hitstopActive,
              "7C spike-free resume: 1 step executed, no burst");

        // Clear remaining 5ms fractional remainder cleanly
        CHECK(app->Tick(0.005).IsOk() && app->CurrentTick() == 22 && app->PendingBacklogTicks() == 0,
              "7C drain 5ms remainder");

        // 7C-2: Mid-frame hitstop triggered inside FixedUpdate during a 3-step (30ms) frame
        state.triggerHitstopOnNextFixed = true;
        state.midFrameHitstopSec = 0.040;
        CHECK(app->Tick(0.030).IsOk(), "7C mid-frame hitstop Tick(30ms)");
        CHECK(app->LastFrameReport().committedSteps == 1 && app->LastFrameReport().wasHitstop &&
                  app->CurrentTick() == 23 && app->PendingBacklogTicks() == 0 && app->IsHitstopActive() &&
                  state.lastUpdateDt == 0.0f && fabs(app->CurrentFrameTime().uiUnscaledDt - 0.030f) < 1e-6f,
              "7C mid-frame hitstop stops remaining substeps, clears burst backlog, preserves uiUnscaledDt");
        for (unsigned f = 0; f < 4; ++f) {
            CHECK(app->Tick(0.010).IsOk() && app->LastFrameReport().committedSteps == 0 &&
                      app->LastFrameReport().wasHitstop,
                  "7C mid-frame hitstop 4x10ms frozen");
        }
        CHECK(!app->IsHitstopActive() && app->CurrentTick() == 23, "7C mid-frame hitstop ended");
        CHECK(app->Tick(0.010).IsOk() && app->LastFrameReport().committedSteps == 1 &&
                  !app->LastFrameReport().wasHitstop && app->CurrentTick() == 24,
              "7C mid-frame hitstop resumes with exactly 1 step (0 burst)");

        // 7C-3: Host Pause preserves hitstop timer while uiUnscaledDt still flows
        CHECK(app->TriggerHitstop(0.030, HitstopPolicy::Replace).IsOk(), "7C arm 30ms hitstop before pause");
        host.NotifyPause(true);
        for (unsigned f = 0; f < 5; ++f) {
            CHECK(app->Tick(0.010).IsOk() && app->LastFrameReport().suppressed &&
                      app->LastFrameReport().committedSteps == 0 &&
                      fabs(app->CurrentFrameTime().uiUnscaledDt - 0.010f) < 1e-6f,
                  "7C paused frame suppressed with uiUnscaledDt flowing");
        }
        CHECK(fabs(app->HitstopRemainingSeconds() - 0.030) < 1e-12, "7C host pause did not drain hitstop timer");
        host.NotifyPause(false);
        // First realtime frame after unpause resets baseline (suppressed)
        CHECK(app->Tick(0.010).IsOk() && app->LastFrameReport().suppressed &&
                  fabs(app->HitstopRemainingSeconds() - 0.030) < 1e-12,
              "7C resume baseline frame does not drain hitstop");
        for (unsigned f = 0; f < 3; ++f) {
            CHECK(app->Tick(0.010).IsOk() && app->LastFrameReport().wasHitstop &&
                      app->LastFrameReport().committedSteps == 0,
                  "7C post-unpause hitstop drains cleanly");
        }
        CHECK(!app->IsHitstopActive(), "7C hitstop drained after unpause");

        CHECK(alloc.TotalAllocs() == allocsAfterInit, "7BC all time-scale & hitstop frames performed 0 heap allocs");

        // Re-Initialize must reset timeScale to 1.0 and clear any active hitstop
        CHECK(app->SetTimeScale(2.5).IsOk() && app->TriggerHitstop(1.0).IsOk(), "7C dirty state before re-init");
        app->Shutdown();
        CHECK(app->Stopped(), "7C Shutdown");
        CHECK(app->Initialize().IsOk(), "7C re-Initialize");
        CHECK(app->TimeScale() == 1.0 && !app->IsHitstopActive() && app->HitstopRemainingTicks() == 0 &&
                  app->FrameTiming() != nullptr && app->FrameTiming()->IsEmpty(),
              "7C re-Initialize resets timeScale, hitstop, and frameTiming cleanly");
        app->Shutdown();
        CHECK(app->Stopped(), "7BC final Shutdown");

        h.MixU64(app->CurrentTick());
        ++outCases;
    }

    // 7D. FrameTimingRing: 120-frame percentiles, wraparound, determinism, live EngineApp recording, 0 heap allocs
    {
        const uint64_t allocsBefore = alloc.TotalAllocs();

        // 7D-1: Empty & single-sample edge cases
        FrameTimingRing ring;
        CHECK(ring.Capacity() == 120u && ring.Count() == 0u && ring.IsEmpty() && !ring.IsFull() &&
                  ring.TotalRecorded() == 0u && ring.HitstopFrameCount() == 0u && ring.SampleAt(0) == nullptr &&
                  ring.Latest() == nullptr,
              "7D empty ring state");
        const FrameTimingSummary emptySum = ring.ComputeSummary();
        CHECK(emptySum.sampleCount == 0u && emptySum.p50Us == 0u && emptySum.p95Us == 0u && emptySum.p99Us == 0u &&
                  emptySum.maxUs == 0u && emptySum.meanUs == 0.0,
              "7D empty summary all zeros");

        ring.Record(100u, 200u, 350u, 1u, false);
        CHECK(ring.Count() == 1u && !ring.IsEmpty() && !ring.IsFull() && ring.TotalRecorded() == 1u &&
                  ring.SampleAt(0) != nullptr && ring.Latest() == ring.SampleAt(0) &&
                  ring.SampleAt(0)->simUs == 100u && ring.SampleAt(0)->renderUs == 200u &&
                  ring.SampleAt(0)->totalUs == 350u && ring.SampleAt(0)->fixedStepsExecuted == 1u &&
                  !ring.SampleAt(0)->wasHitstop && ring.SampleAt(1) == nullptr,
              "7D single sample recorded accurately");
        const FrameTimingSummary singleSum = ring.ComputeSummary();
        CHECK(singleSum.sampleCount == 1u && singleSum.p50Us == 350u && singleSum.p95Us == 350u &&
                  singleSum.p99Us == 350u && singleSum.maxUs == 350u && singleSum.meanUs == 350.0,
              "7D single sample summary exact");

        // 7D-2: Exact 120-sample scrambled distribution: k * 100 us for k = 1..120
        // gcd(37, 120) == 1 so (i * 37) % 120 visits every index 0..119 exactly once in scrambled order.
        ring.Reset();
        FrameTimingRing reverseRing;
        for (uint32_t i = 0; i < 120u; ++i) {
            const uint32_t k = ((i * 37u) % 120u) + 1u;
            const uint64_t totalUs = static_cast<uint64_t>(k) * 100u;
            const uint64_t simUs = static_cast<uint64_t>(k) * 40u;
            const uint64_t renderUs = static_cast<uint64_t>(k) * 50u;
            ring.Record(simUs, renderUs, totalUs, k % 4u, (k % 10u) == 0u);

            const uint32_t kr = 120u - i;
            reverseRing.Record(static_cast<uint64_t>(kr) * 40u, static_cast<uint64_t>(kr) * 50u,
                               static_cast<uint64_t>(kr) * 100u, kr % 4u, (kr % 10u) == 0u);
        }
        CHECK(ring.IsFull() && ring.Count() == 120u && ring.TotalRecorded() == 120u && ring.HitstopFrameCount() == 12u,
              "7D 120-frame full ring metadata");

        const FrameTimingSummary sTotal = ring.ComputeSummary(FrameTimingMetric::Total);
        CHECK(sTotal.sampleCount == 120u && sTotal.p50Us == 6000u && sTotal.p95Us == 11400u &&
                  sTotal.p99Us == 11900u && sTotal.maxUs == 12000u && fabs(sTotal.meanUs - 6050.0) < 1e-9,
              "7D exact 120-frame Total percentiles (p50=6000, p95=11400, p99=11900, max=12000, mean=6050)");

        const FrameTimingSummary sSim = ring.ComputeSummary(FrameTimingMetric::Sim);
        CHECK(sSim.sampleCount == 120u && sSim.p50Us == 2400u && sSim.p95Us == 4560u && sSim.p99Us == 4760u &&
                  sSim.maxUs == 4800u && fabs(sSim.meanUs - 2420.0) < 1e-9,
              "7D exact 120-frame Sim percentiles");

        const FrameTimingSummary sRender = ring.ComputeSummary(FrameTimingMetric::Render);
        CHECK(sRender.sampleCount == 120u && sRender.p50Us == 3000u && sRender.p95Us == 5700u &&
                  sRender.p99Us == 5950u && sRender.maxUs == 6000u && fabs(sRender.meanUs - 3025.0) < 1e-9,
              "7D exact 120-frame Render percentiles");

        // Order invariance: scrambled ring and reverse ring produce bit-identical summary
        const FrameTimingSummary revSum = reverseRing.ComputeSummary();
        CHECK(revSum.p50Us == sTotal.p50Us && revSum.p95Us == sTotal.p95Us && revSum.p99Us == sTotal.p99Us &&
                  revSum.maxUs == sTotal.maxUs && revSum.meanUs == sTotal.meanUs &&
                  revSum.sampleCount == sTotal.sampleCount,
              "7D insertion-order-invariant bit-exact summary");

        // 7D-3: Full wraparound evicts all 120 old high spikes cleanly
        FrameTimingRing wrapRing;
        for (uint32_t i = 0; i < 120u; ++i) {
            wrapRing.Record(50000u + i, 50000u + i, 100000u + i * 1000u, 2u, true);
        }
        CHECK(wrapRing.HitstopFrameCount() == 120u && wrapRing.ComputeSummary().maxUs == 219000u,
              "7D pre-wraparound high spikes present");
        for (uint32_t i = 1; i <= 120u; ++i) {
            wrapRing.Record(i * 4u, i * 5u, i * 10u, 1u, false);
        }
        CHECK(wrapRing.Count() == 120u && wrapRing.TotalRecorded() == 240u && wrapRing.HitstopFrameCount() == 0u,
              "7D full wraparound evicted all old hitstop spikes");
        CHECK(wrapRing.SampleAt(0)->totalUs == 10u && wrapRing.SampleAt(119)->totalUs == 1200u &&
                  wrapRing.Latest()->totalUs == 1200u && wrapRing.SampleAt(120) == nullptr,
              "7D full wraparound chronological indexing exact");
        const FrameTimingSummary wrapSum = wrapRing.ComputeSummary();
        CHECK(wrapSum.sampleCount == 120u && wrapSum.p50Us == 600u && wrapSum.p95Us == 1140u &&
                  wrapSum.p99Us == 1190u && wrapSum.maxUs == 1200u && fabs(wrapSum.meanUs - 605.0) < 1e-9,
              "7D full wraparound exact percentiles");

        // Partial wraparound: push 37 more frames (values 1210..1570 in steps of 10)
        // Retained set becomes {380, 390, ..., 1570} (120 values = (37 + k) * 10 for k=1..120)
        for (uint32_t i = 121u; i <= 157u; ++i) {
            wrapRing.Record(i * 4u, i * 5u, i * 10u, 1u, (i % 2u) == 0u);
        }
        CHECK(wrapRing.Count() == 120u && wrapRing.TotalRecorded() == 277u &&
                  wrapRing.SampleAt(0)->totalUs == 380u && wrapRing.SampleAt(119)->totalUs == 1570u &&
                  wrapRing.Latest()->totalUs == 1570u,
              "7D partial wraparound chronological endpoints exact");
        const FrameTimingSummary partSum = wrapRing.ComputeSummary();
        CHECK(partSum.sampleCount == 120u && partSum.p50Us == 970u && partSum.p95Us == 1510u &&
                  partSum.p99Us == 1560u && partSum.maxUs == 1570u && fabs(partSum.meanUs - 975.0) < 1e-9,
              "7D partial wraparound exact percentiles");

        CHECK(alloc.TotalAllocs() == allocsBefore, "7D standalone FrameTimingRing performs 0 heap allocations");

        // 7D-4: Live EngineApp automatic recording over 150 frames (with deterministic clock + hitstop) and 0 allocs
        struct TimingPluginState {
            pal::HeadlessHost* host = nullptr;
            double simStepSec = 0.0;
            double renderSec = 0.0;
        };
        class TimingPlugin final : public IPlugin {
        public:
            explicit TimingPlugin(TimingPluginState& s) noexcept : m_s(s) {}
            StringView Name() const override { return "TimingProbe"; }
            Result<void> Build(PluginContext& ctx) override {
                Result<void> r = ctx.RegisterStageSystem(
                    Stage::FixedUpdate, "SimWork",
                    {[](void* p, float) {
                         auto* s = static_cast<TimingPluginState*>(p);
                         s->host->now += s->simStepSec;
                     },
                     &m_s});
                if (!r) {
                    return r;
                }
                return ctx.RegisterStageSystem(
                    Stage::Render, "RenderWork",
                    {[](void* p, float) {
                         auto* s = static_cast<TimingPluginState*>(p);
                         s->host->now += s->renderSec;
                     },
                     &m_s});
            }

        private:
            TimingPluginState& m_s;
        };

        pal::HeadlessHost tHost;
        pal::PlatformHostServices tHs = tHost.Services();
        tHs.memory = &alloc;
        EngineConfig tCfg{};
        tCfg.fixedDeltaSeconds = 0.010;
        tCfg.maxFrameDelta = 0.250;
        tCfg.maxSubSteps = 4;
        tCfg.headless = false;

        Unique<EngineApp> tApp = MakeUnique<EngineApp>(alloc.Context(), tCfg);
        TimingPluginState ts{&tHost, 0.0, 0.0};
        CHECK(static_cast<bool>(tApp) && tApp->Inject(tHs).IsOk(), "7D live setup");
        CHECK(tApp->AddPlugin(OwnPlugin<TimingPlugin>(alloc, ts)).IsOk(), "7D live plugin");
        CHECK(tApp->Initialize().IsOk(), "7D live Initialize");

        const uint64_t liveAllocsAfterInit = alloc.TotalAllocs();
        // Push 30 warmup frames (evicted by the next 120 frames)
        for (uint32_t f = 0; f < 30u; ++f) {
            ts.simStepSec = 0.020; // 20000 us
            ts.renderSec = 0.010;  // 10000 us
            CHECK(tApp->Tick(0.010).IsOk(), "7D warmup Tick");
        }
        // Trigger 10ms x 10 = 100ms hitstop for the first 10 frames of the retained 120-frame window
        CHECK(tApp->TriggerHitstop(0.100, HitstopPolicy::Replace).IsOk(), "7D arm 100ms hitstop");
        for (uint32_t k = 1u; k <= 120u; ++k) {
            // During first 10 frames (hitstop), FixedUpdate does not run (simUs == 0), Render runs (k * 100 us).
            // During frames 11..120, FixedUpdate runs once (k * 50 us) and Render runs (k * 50 us) -> total k * 100 us.
            if (k <= 10u) {
                ts.simStepSec = 0.005; // won't run during hitstop!
                ts.renderSec = static_cast<double>(k) * 0.000100;
            } else {
                ts.simStepSec = static_cast<double>(k) * 0.000050;
                ts.renderSec = static_cast<double>(k) * 0.000050;
            }
            CHECK(tApp->Tick(0.010).IsOk(), "7D retained window Tick");
        }

        const FrameTimingRing* liveRing = tApp->FrameTiming();
        CHECK(liveRing != nullptr && liveRing->Count() == 120u && liveRing->TotalRecorded() == 150u &&
                  liveRing->HitstopFrameCount() == 10u,
              "7D live ring count=120 total=150 hitstop=10");
        // Verify first 10 retained samples recorded wasHitstop=true, fixedStepsExecuted=0, simUs=0
        for (size_t i = 0; i < 10u; ++i) {
            const FrameTimingSample* smp = liveRing->SampleAt(i);
            CHECK(smp != nullptr && smp->wasHitstop && smp->fixedStepsExecuted == 0u && smp->simUs == 0u &&
                      smp->renderUs == (i + 1u) * 100u && smp->totalUs == (i + 1u) * 100u,
                  "7D live hitstop sample fields exact");
        }
        // Verify frames 10..119 recorded wasHitstop=false, fixedStepsExecuted=1, simUs=renderUs=(i+1)*50, totalUs=(i+1)*100
        for (size_t i = 10u; i < 120u; ++i) {
            const FrameTimingSample* smp = liveRing->SampleAt(i);
            const uint64_t k = static_cast<uint64_t>(i + 1u);
            CHECK(smp != nullptr && !smp->wasHitstop && smp->fixedStepsExecuted == 1u && smp->simUs == k * 50u &&
                      smp->renderUs == k * 50u && smp->totalUs == k * 100u,
                  "7D live normal sample fields exact");
        }
        const FrameTimingSummary liveSum = tApp->FrameTimingStats(FrameTimingMetric::Total);
        CHECK(liveSum.sampleCount == 120u && liveSum.p50Us == 6000u && liveSum.p95Us == 11400u &&
                  liveSum.p99Us == 11900u && liveSum.maxUs == 12000u && fabs(liveSum.meanUs - 6050.0) < 1e-9,
              "7D live EngineApp FrameTimingStats exact");
        CHECK(alloc.TotalAllocs() == liveAllocsAfterInit,
              "7D 150 live EngineApp frames + summary computation performed 0 heap allocations");

        tApp->ResetFrameTiming();
        CHECK(tApp->FrameTiming()->IsEmpty() && tApp->FrameTimingStats().sampleCount == 0u,
              "7D ResetFrameTiming clears ring");
        tApp->Shutdown();
        CHECK(tApp->Stopped() && tApp->FrameTiming() == nullptr && tApp->FrameTimingStats().sampleCount == 0u,
              "7D post-Shutdown FrameTiming null & empty summary");

        h.MixU64(liveSum.p50Us);
        h.MixU64(liveSum.p95Us);
        h.MixU64(liveSum.p99Us);
        h.MixU64(liveSum.maxUs);
        ++outCases;
    }

    outHash = h.value;
    return true;
}

} // namespace
} // namespace nova::harden_kernel

// Guard against EngineApp bloating onto 64 KiB WASM stacks (RuntimeTables lives on host heap; ~5.4 KiB vs ~140 KiB).
static_assert(sizeof(nova::EngineApp) <= 8192, "EngineApp must stay compact (<= 8 KiB) for 64 KiB WASM stack safety");

int main() {
    using namespace nova;
    using namespace nova::harden_kernel;

    MemoryAccounting accounting;
    const MemoryDomainId rootDomain = accounting.CreateDomain("HardenKernelRoot");
    const MemoryDomainId kernelDomain = accounting.CreateDomain("KernelLifecycle", rootDomain);
    if (rootDomain == kInvalidMemoryDomain || kernelDomain == kInvalidMemoryDomain) {
        fprintf(stderr, "FAIL: CreateDomain failed\n");
        return 1;
    }

    TrackedAllocator alloc(accounting, kernelDomain);

    uint64_t dagHash = 0;
    uint32_t dagCases = 0;
    uint64_t malformedHash = 0;
    uint32_t malformedCases = 0;
    uint64_t rollbackHash = 0;
    uint32_t rollbackCases = 0;
    uint64_t guardsHash = 0;
    uint32_t guardsCases = 0;
    uint64_t reloadHash = 0;
    uint32_t reloadCycles = 0;
    uint64_t peakWin1 = 0;
    uint64_t peakWin2 = 0;
    uint64_t fixedStepHash = 0;
    uint32_t fixedStepCases = 0;
    uint64_t hitstopTimingHash = 0;
    uint32_t hitstopTimingCases = 0;

    {
        StringInternTable internTable(alloc.Context());
        StringName pulseEvent;
        if (!internTable.TryIntern("KernelHardenPulse", pulseEvent)) {
            fprintf(stderr, "FAIL: TryIntern failed\n");
            return 1;
        }

        if (!RunSuiteDagTopology(alloc, pulseEvent, dagHash, dagCases)) {
            return 1;
        }
        if (!RunSuiteDagMalformed(alloc, malformedHash, malformedCases)) {
            return 1;
        }
        if (!RunSuiteMidInitRollback(alloc, pulseEvent, rollbackHash, rollbackCases)) {
            return 1;
        }
        if (!RunSuiteContractGuards(alloc, pulseEvent, guardsHash, guardsCases)) {
            return 1;
        }
        if (!RunSuiteReload200x(alloc, accounting, kernelDomain, pulseEvent, reloadHash, reloadCycles, peakWin1,
                                peakWin2)) {
            return 1;
        }
        if (!RunSuiteFixedStepAccounting(alloc, fixedStepHash, fixedStepCases)) {
            return 1;
        }
        if (!RunSuiteHitstopAndFrameTiming(alloc, hitstopTimingHash, hitstopTimingCases)) {
            return 1;
        }
    }

    const MemoryGlobalStats global = accounting.Global();
    const MemoryDomainStats dom = accounting.Stats(kernelDomain);

    const bool zeroLeaks = (alloc.ActiveCount() == 0) && (alloc.ActiveBytes() == 0) &&
                           (alloc.TotalAllocs() == alloc.TotalFrees()) && (alloc.TotalAllocs() > 0) &&
                           (alloc.InvalidDeallocs() == 0) && (alloc.CrossDeallocs() == 0) &&
                           (global.activeBytes == 0) && (global.reservedBytes == 0) && (global.pendingFreeBytes == 0) &&
                           (dom.allocationCount == dom.releaseCount) && (dom.allocationCount == alloc.TotalAllocs()) &&
                           (global.failureCount == alloc.InjectedFailures()) && (alloc.InjectedFailures() > 0);
    ++g_runner.checks;
    if (!zeroLeaks) {
        ++g_runner.failures;
        fprintf(stderr,
                "FAIL: leak or accounting mismatch active=%llu/%llu allocs=%llu/%llu invalid=%llu cross=%llu "
                "global_active=%llu global_res=%llu\n",
                static_cast<unsigned long long>(alloc.ActiveCount()),
                static_cast<unsigned long long>(alloc.ActiveBytes()),
                static_cast<unsigned long long>(alloc.TotalAllocs()),
                static_cast<unsigned long long>(alloc.TotalFrees()),
                static_cast<unsigned long long>(alloc.InvalidDeallocs()),
                static_cast<unsigned long long>(alloc.CrossDeallocs()),
                static_cast<unsigned long long>(global.activeBytes),
                static_cast<unsigned long long>(global.reservedBytes));
        return 1;
    }

    Hasher overall;
    overall.MixU64(dagHash);
    overall.MixU64(malformedHash);
    overall.MixU64(rollbackHash);
    overall.MixU64(guardsHash);
    overall.MixU64(reloadHash);
    overall.MixU64(fixedStepHash);
    overall.MixU64(hitstopTimingHash);
    overall.MixU64(g_runner.checks);

    printf("SUITE_DAG_TOPOLOGY cases=%u hash=%016llx\n", dagCases, static_cast<unsigned long long>(dagHash));
    printf("SUITE_DAG_MALFORMED cases=%u hash=%016llx\n", malformedCases, static_cast<unsigned long long>(malformedHash));
    printf("SUITE_MID_INIT_ROLLBACK cases=%u hash=%016llx\n", rollbackCases,
           static_cast<unsigned long long>(rollbackHash));
    printf("SUITE_CONTRACT_GUARDS cases=%u hash=%016llx\n", guardsCases, static_cast<unsigned long long>(guardsHash));
    printf("SUITE_RELOAD_200X cycles=%u peak_w1=%llu peak_w2=%llu hash=%016llx\n", reloadCycles,
           static_cast<unsigned long long>(peakWin1), static_cast<unsigned long long>(peakWin2),
           static_cast<unsigned long long>(reloadHash));
    printf("SUITE_FIXED_STEP_ACCOUNTING cases=%u hash=%016llx\n", fixedStepCases,
           static_cast<unsigned long long>(fixedStepHash));
    printf("SUITE_HITSTOP_AND_FRAME_TIMING cases=%u hash=%016llx\n", hitstopTimingCases,
           static_cast<unsigned long long>(hitstopTimingHash));
    printf("ALLOC_DETAIL total_allocs=%llu total_frees=%llu active_count=%llu active_bytes=%llu "
           "invalid_deallocs=%llu cross_deallocs=%llu injected_ooms=%llu global_peak_bytes=%llu\n",
           static_cast<unsigned long long>(alloc.TotalAllocs()), static_cast<unsigned long long>(alloc.TotalFrees()),
           static_cast<unsigned long long>(alloc.ActiveCount()), static_cast<unsigned long long>(alloc.ActiveBytes()),
           static_cast<unsigned long long>(alloc.InvalidDeallocs()),
           static_cast<unsigned long long>(alloc.CrossDeallocs()),
           static_cast<unsigned long long>(alloc.InjectedFailures()),
           static_cast<unsigned long long>(global.peakActiveBytes));
    printf("NOVA_HARDEN_KERNEL_PASS checks=%llu failures=%llu leaks=0 reload_cycles=%u overall_hash=%016llx\n",
           static_cast<unsigned long long>(g_runner.checks), static_cast<unsigned long long>(g_runner.failures),
           reloadCycles, static_cast<unsigned long long>(overall.value));
    return 0;
}
