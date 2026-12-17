#include "runner.hpp"
#include <atomic>
#include <stdio.h>
#include <string.h>
#include <time.h>
#if !defined(__EMSCRIPTEN__) && !NOVA_SINGLE_THREADED
#include <thread>
#define NOVA_POOL_TEST 1
#else
#define NOVA_POOL_TEST 0
#endif

namespace {
using namespace nova;
using namespace nova::jobs;
using namespace nova::headless;

#define NOVA_CHECK(expr)                                                                                               \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, #expr);                                             \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
constexpr Identity kTicket{1, UINT64_C(0x100000001), 3, 1};

bool Platform() {
    pal::HeadlessHost host;
    pal::PlatformHostServices services = host.Services();
    NOVA_CHECK(services.Validate());
    for (unsigned i = 0; i < 5; ++i) {
        pal::PlatformHostServices partial = services;
        if (i == 0) {
            partial.clock = nullptr;
        }
        if (i == 1) {
            partial.memory = nullptr;
        }
        if (i == 2) {
            partial.vfs = nullptr;
        }
        if (i == 3) {
            partial.io = nullptr;
        }
        if (i == 4) {
            partial.lifecycle = nullptr;
        }
        Unique<EngineApp> owned = MakeUnique<EngineApp>(host.heap.Context());
        NOVA_CHECK(owned);
        EngineApp& invalid = *owned;
        NOVA_CHECK(!invalid.Inject(partial) && invalid.Initialize().Code() == ErrorCode::MissingDependency);
    }
    NOVA_CHECK(host.Query(pal::Capability::Workers).status == pal::Availability::Available &&
               host.Query(pal::Capability::Workers).value == 0);
    NOVA_CHECK(host.Query(pal::Capability::Glyph).status == pal::Availability::Unavailable);
    NOVA_CHECK(services.RequestImage().Code() == ErrorCode::UnsupportedPlatform);
    pal::FrameClock clock;
    Unique<EngineApp> instance =
        MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.fixedDeltaSeconds = .125, .headless = true});
    NOVA_CHECK(instance);
    EngineApp& app = *instance;
    NOVA_CHECK(app.Inject(services) && app.Initialize());
    host.now = 10;
    NOVA_CHECK(app.Tick(clock.Sample(services)) && host.pumps == 1 && app.CurrentTick() == 0);
    host.now = 9;
    NOVA_CHECK(app.Tick(clock.Sample(services)) && app.CurrentTick() == 0);
    host.now = 10.125;
    NOVA_CHECK(app.Tick(clock.Sample(services)) && app.CurrentTick() == 1);
    host.NotifyPause(true);
    host.NotifyPause(true);
    NOVA_CHECK(app.StepFixedTicks(3) && app.CurrentTick() == 1 && host.releases == 1);
    host.now = 100;
    NOVA_CHECK(app.Tick(clock.Sample(services)) && host.pumps == 5);
    host.NotifyPause(false);
    host.NotifyPause(false);
    host.now = 150;
    NOVA_CHECK(app.Tick(clock.Sample(services)) && app.CurrentTick() == 1 && host.Revision() == 2);
    host.now += .125;
    NOVA_CHECK(app.Tick(clock.Sample(services)) && app.CurrentTick() == 2);
    NOVA_CHECK(app.Tick(2) && app.CurrentTick() == 4 && app.DroppedBacklogSeconds() == 1.75);
    app.Shutdown();
    return true;
}

struct Read {
    unsigned calls = 0;
    unsigned destroyed = 0;
    pal::Ticket ticket{};
    uint8_t value = 0;
    static void Accept(void* ptr, pal::Ticket ticket, Result<Array<uint8_t>>&& bytes) {
        Read& read = *static_cast<Read*>(ptr);
        ++read.calls;
        read.ticket = ticket;
        if (bytes && !bytes.Value().IsEmpty()) {
            read.value = bytes.Value().Data()[0];
        }
    }
    pal::ReadCallback CallbackForRead() {
        return {Accept, this, [](void* ptr) noexcept { ++static_cast<Read*>(ptr)->destroyed; }};
    }
};
bool Files() {
    pal::HeadlessHost host;
    const StringView bad[] = {"res://",
                              "res:///x",
                              "C:/x",
                              "res://a//b",
                              "res://a/../x",
                              "res://user://x",
                              "user://../res://x",
                              "res://\\x",
                              "user://C:/x",
                              "user://x/",
                              StringView("user://a\0b", 10),
                              "res://\xff"};
    for (StringView path : bad) {
        NOVA_CHECK(!pal::Normalize(path, host.heap.Context()));
    }
    const uint8_t data[] = {77};
    NOVA_CHECK(!host.WriteUser("res://fixture", {data, 1}));
    NOVA_CHECK(host.WriteUser("user://./fixture", {data, 1}));
    NOVA_CHECK(host.ReadFileSync("user://fixture").Value().Data()[0] == 77);
    NOVA_CHECK(host.ReadFileSync("res://fixture").Value().Data()[0] == 1);
    NOVA_CHECK(host.ReadFileSync("user://unknown").Code() == ErrorCode::NotFound);
    Read read;
    char path[] = "user://fixture";
    const uint64_t before = host.heap.ActiveCount();
    Result<pal::Ticket> a = host.ReadFileAsync(path, read.CallbackForRead());
    path[7] = 'z';
    NOVA_CHECK(a && read.calls == 0);
    host.Pump();
    host.Pump();
    NOVA_CHECK(read.calls == 1 && read.value == 77 && read.ticket == a.Value() && read.destroyed == 1);
    Result<pal::Ticket> b = host.ReadFileAsync("res://fixture", read.CallbackForRead());
    NOVA_CHECK(b && host.Cancel(b.Value()) && !host.Cancel(b.Value()));
    host.Pump();
    NOVA_CHECK(read.calls == 1 && read.destroyed == 2);
    for (unsigned n = 0; n < 3; ++n) {
        host.SetOwner(1, 1, 1);
        NOVA_CHECK(host.ReadFileAsync("res://fixture", read.CallbackForRead()));
        host.SetOwner(n == 0 ? 2 : 1, n == 1 ? kTicket.world : 1, n == 2 ? 2 : 1);
        host.Pump();
    }
    NOVA_CHECK(host.discarded == 3 && read.calls == 1 && read.destroyed == 5 && host.heap.ActiveCount() == before);
    for (unsigned i = 0; i < 8; ++i) {
        NOVA_CHECK(host.ReadFileAsync("res://fixture", read.CallbackForRead()));
    }
    NOVA_CHECK(host.ReadFileAsync("res://fixture", read.CallbackForRead()).Code() == ErrorCode::OutOfCapacity);
    host.Pump();
    NOVA_CHECK(read.calls == 9 && read.destroyed == 14 && host.heap.ActiveCount() == before);
    return true;
}

bool Graphs() {
    const StringView a[] = {"A"};
    const StringView b[] = {"B"};
    System systems[] = {{"A", 3}, {"B", 2}, {"C", 1}};
    Chain chain;
    systems[0].access.reads = 1;
    systems[1].access.reads = 1;
    systems[2].access.writes = 1;
    Result<Plan> plan = Compile({systems, 3}, chain);
    NOVA_CHECK(plan && plan.Value().Valid() && plan.Value().order[0] == 2);
    NOVA_CHECK(plan.Value().requiresMask[0] == 4 && plan.Value().requiresMask[1] == 4);
    systems[0].access.externalWrites = 1;
    systems[1].access.externalReads = 1;
    systems[1].after = {a, 1};
    plan = Compile({systems, 3}, chain);
    NOVA_CHECK(plan && plan.Value().order[1] == 0 && plan.Value().requiresMask[1] == 5);
    Result<Plan> repeat = Compile({systems, 3}, chain);
    NOVA_CHECK(repeat && repeat.Value().order[1] == 0);
    systems[2].after = {b, 1};
    systems[0].after = {b, 1};
    NOVA_CHECK(Compile({systems, 3}, chain).Code() == ErrorCode::CyclicDependency && chain.size == 3);
    NOVA_CHECK(chain.names[0] == "A" && chain.names[1] == "B" && chain.names[2] == "A");
    systems[0].after = {};
    systems[1].barrier = 1;
    NOVA_CHECK(Compile({systems, 3}, chain).Code() == ErrorCode::InvalidState && chain.size == 2 &&
               chain.names[0] == "B" && chain.names[1] == "A");
    systems[1].barrier = 0;
    systems[1].stage = Stage::First;
    NOVA_CHECK(!Compile({systems, 3}, chain));
    systems[1].stage = Stage::FixedUpdate;
    const StringView missing[] = {"absent"};
    systems[1].after = {missing, 1};
    NOVA_CHECK(Compile({systems, 3}, chain).Code() == ErrorCode::MissingDependency && chain.names[1] == "absent");
    return true;
}

struct Dependency {
    JobSystem* jobs = nullptr;
    unsigned data[3]{};
    std::atomic<unsigned> released{0};
    bool fail = false;
    static Result<void> Work(void* ptr, unsigned i) {
        Dependency& d = *static_cast<Dependency*>(ptr);
        if (d.jobs->Wait(kTicket).Code() != ErrorCode::InvalidState) {
            return Error{ErrorCode::InternalError};
        }
        if (i == 1 && d.fail) {
            return Error{ErrorCode::IOError};
        }
        d.data[i] = i == 2 ? d.data[0] + d.data[1] : i + 1;
        return {};
    }
    static void Release(void* ptr, unsigned) {
        ++static_cast<Dependency*>(ptr)->released;
    }
};
bool Dependencies(unsigned workers) {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), workers));
    Dependency d;
    d.jobs = &jobs;
    Plan plan;
    plan.count = 3;
    plan.order[1] = 1;
    plan.order[2] = 2;
    plan.requiresMask[2] = 3;
    NOVA_CHECK(jobs.Submit(plan, kTicket, d.Work, &d, d.Release));
    {
        NoWaitScope critical;
        NOVA_CHECK(jobs.Wait(kTicket).Code() == ErrorCode::InvalidState);
    }
    NOVA_CHECK(jobs.Wait(kTicket) && d.data[2] == 3 && d.released == 3);
    d.fail = true;
    d.data[2] = 0;
    NOVA_CHECK(jobs.Submit(plan, kTicket, d.Work, &d, d.Release));
    Result<void> status = jobs.Wait(kTicket);
    NOVA_CHECK(status.Code() == ErrorCode::IOError && status.GetError().position == 1 && d.data[2] == 0);
    plan.count = 1;
    d.released = 0;
    for (unsigned i = 0; i < 128; ++i) {
        d.data[0] = 0;
        NOVA_CHECK(jobs.Submit(plan, kTicket, d.Work, &d, d.Release) && jobs.Wait(kTicket));
        NOVA_CHECK(jobs.Last().claimed == 1 && jobs.Last().returned == 1 && d.data[0] == 1);
    }
    NOVA_CHECK(d.released == 128);
    plan.order[0] = 1;
    NOVA_CHECK(!jobs.Submit(plan, kTicket, d.Work, &d));
    if (jobs.Workers()) {
        NOVA_CHECK(jobs.Last().sleeps > 0);
    }
    return true;
}

struct Transform {
    bool duplicate = false;
    bool fail = false;
    std::atomic<unsigned> calls{0};
    static Result<void> Apply(void* ptr, unsigned node, Chunk range, Span<const uint32_t> inputs,
                              Span<Output> outputs) {
        Transform& t = *static_cast<Transform*>(ptr);
        ++t.calls;
        if (t.fail && node == 1) {
            return Error{ErrorCode::IOError};
        }
        for (unsigned i = 0; i < range.count; ++i) {
            const unsigned key = t.duplicate ? 42 : 513 - range.start - i;
            outputs[i] = {inputs[i] * 17 + 3, {7, 2, 3, key, 0}};
        }
        return {};
    }
};
bool Chunks(unsigned workers) {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), workers));
    Batch batch(heap.Context());
    FixedArray<uint32_t, 513> input;
    FixedArray<uint32_t, 513> output;
    FixedArray<Fact, 513> facts;
    Transform t;
    for (unsigned i = 0; i < 513; ++i) {
        input[i] = i;
    }
    NOVA_CHECK(batch.ParallelFor(jobs, kTicket, input.AsSpan(), 2, t.Apply, &t).Code() == ErrorCode::OutOfCapacity &&
               t.calls == 0);
    for (unsigned grain : {256u, 128u}) {
        output.Fill(99);
        NOVA_CHECK(batch.ParallelFor(jobs, kTicket, input.AsSpan(), 8, t.Apply, &t, grain));
        input[0] = 44;
        if (grain == 256) {
            NOVA_CHECK(batch.Chunks().Size() == 3 && batch.Chunks()[0].count == 256 && batch.Chunks()[1].count == 256 &&
                       batch.Chunks()[2].count == 1);
        }
        if (!jobs.Workers()) {
            Result<bool> done = jobs.Pump(1);
            NOVA_CHECK(done && !done.Value() && output[0] == 99 && output[512] == 99);
        }
        NOVA_CHECK(batch.Finish(kTicket, output.AsSpan(), facts.AsSpan()));
        input[0] = 0;
        for (unsigned i = 0; i < 513; ++i) {
            NOVA_CHECK(output[i] == i * 17 + 3 && facts[i].sourceKey == i + 1);
        }
        printf("merge grain=%u hash=%llu\n", grain, static_cast<unsigned long long>(Fnv1a64(output.Data(), 513 * 4)));
        for (unsigned i = 0; i < 513; ++i) {
            const Fact& f = facts[i];
            printf("%u %llu %u %u %llu %u\n", output[i], static_cast<unsigned long long>(f.tick), f.phase,
                   f.producerOrder, static_cast<unsigned long long>(f.sourceKey), f.ordinal);
        }
    }
    output.Fill(88);
    for (unsigned i = 0; i < 4; ++i) {
        t.duplicate = i == 0;
        t.fail = i == 1;
        NOVA_CHECK(batch.ParallelFor(jobs, kTicket, input.AsSpan(), 3, t.Apply, &t));
        Identity current = kTicket;
        if (i == 2) {
            current.world = 1;
        }
        Result<void> status = i == 3 ? batch.Cancel() : batch.Finish(current, output.AsSpan(), facts.AsSpan());
        NOVA_CHECK(status.Code() == (i == 0   ? ErrorCode::DuplicateKey
                                     : i == 1 ? ErrorCode::IOError
                                              : ErrorCode::Canceled));
        NOVA_CHECK(output[0] == 88 && output[512] == 88 && !jobs.Busy() && jobs.Last().returned == jobs.Last().claimed);
    }
    return true;
}

#if NOVA_POOL_TEST
struct Gate {
    JobSystem* jobs = nullptr;
    std::atomic<unsigned> entered{0};
    std::atomic<unsigned> allow{32};
    bool cancel = false;
    static Result<void> Apply(void* ptr, unsigned node, Chunk range, Span<const uint32_t> inputs,
                              Span<Output> outputs) {
        Gate& gate = *static_cast<Gate*>(ptr);
        ++gate.entered;
        if (gate.cancel) {
            while (!gate.jobs->CancellationRequested()) {
                std::this_thread::yield();
            }
        } else {
            while (gate.allow != node) {
                std::this_thread::yield();
            }
        }
        Transform t;
        return t.Apply(&t, node, range, inputs, outputs);
    }
};
uint64_t Now() {
    timespec time{};
    clock_gettime(CLOCK_MONOTONIC, &time);
    return static_cast<uint64_t>(time.tv_sec) * 1000000 + static_cast<uint64_t>(time.tv_nsec) / 1000;
}
bool OutOfOrder() {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), 3) && jobs.Workers() == 3);
    Batch batch(heap.Context());
    FixedArray<uint32_t, 513> input;
    FixedArray<uint32_t, 513> output;
    FixedArray<Fact, 513> facts;
    for (unsigned i = 0; i < 513; ++i) {
        input[i] = i;
    }
    Gate gate;
    gate.jobs = &jobs;
    const unsigned orders[][3] = {{2, 0, 1}, {2, 1, 0}};
    for (const auto& order : orders) {
        gate.allow = 32;
        gate.entered = 0;
        NOVA_CHECK(batch.ParallelFor(jobs, kTicket, input.AsSpan(), 3, gate.Apply, &gate));
        while (gate.entered < 3) {
            std::this_thread::yield();
        }
        for (unsigned i = 0; i < 3; ++i) {
            gate.allow = order[i];
            while (jobs.Progress().returned <= i) {
                std::this_thread::yield();
            }
        }
        NOVA_CHECK(batch.Finish(kTicket, output.AsSpan(), facts.AsSpan()));
        const Metrics m = jobs.Last();
        NOVA_CHECK(m.stolen == 2 && m.claimed == 3 && m.returned == 3 && m.peakReady == 3);
        for (unsigned i = 0; i < 3; ++i) {
            NOVA_CHECK(m.completion[i] == order[i]);
        }
        for (unsigned i = 0; i < 513; ++i) {
            NOVA_CHECK(output[i] == i * 17 + 3 && facts[i].sourceKey == i + 1);
        }
    }
    gate.cancel = true;
    gate.entered = 0;
    output.Fill(33);
    NOVA_CHECK(batch.ParallelFor(jobs, kTicket, input.AsSpan(), 8, gate.Apply, &gate, 128));
    while (gate.entered < 3) {
        std::this_thread::yield();
    }
    NOVA_CHECK(batch.Cancel().Code() == ErrorCode::Canceled);
    NOVA_CHECK(output[0] == 33 && jobs.Last().returned == 3 && jobs.Last().claimed == 3 && gate.entered == 3);
    return true;
}
bool Measure(unsigned workers) {
    HeapAllocator heap;
    JobSystem jobs;
    NOVA_CHECK(jobs.Start(heap.Context(), workers));
    Dependency d;
    d.jobs = &jobs;
    Plan plan;
    plan.count = 3;
    plan.order[1] = 1;
    plan.order[2] = 2;
    plan.requiresMask[2] = 3;
    unsigned stolen = 0;
    uint64_t dispatch = 0;
    uint64_t waits[101]{};
    const uint64_t start = Now();
    for (unsigned i = 0; i < 101; ++i) {
        const uint64_t before = Now();
        NOVA_CHECK(jobs.Submit(plan, kTicket, d.Work, &d));
        const uint64_t sent = Now();
        NOVA_CHECK(jobs.Wait(kTicket));
        const uint64_t wait = Now() - sent;
        dispatch += sent - before;
        stolen += jobs.Last().stolen;
        unsigned j = i;
        while (j && waits[j - 1] > wait) {
            waits[j] = waits[j - 1];
            --j;
        }
        waits[j] = wait;
    }
    fprintf(stderr,
            "workers=%u n=101 submit_us=%llu wait_p50_us=%llu wait_p95_us=%llu total_us=%llu stolen=%u peak=%u "
            "sleeps=%llu\n",
            jobs.Workers(), static_cast<unsigned long long>(dispatch), static_cast<unsigned long long>(waits[50]),
            static_cast<unsigned long long>(waits[95]), static_cast<unsigned long long>(Now() - start), stolen,
            jobs.Last().peakReady, static_cast<unsigned long long>(jobs.Last().sleeps));
    return true;
}
#endif

struct Log {
    unsigned value = 0;
    unsigned first = 0;
    unsigned second = 0;
    void Append(unsigned n) {
        value = value * 10 + n;
    }
};
bool Registry() {
    ServiceRegistry registry;
    EffectScope full(0);
    EffectScope a;
    EffectScope b;
    unsigned one = 1;
    unsigned two = 2;
    NOVA_CHECK(!registry.Register<unsigned>(nullptr, a));
    NOVA_CHECK(registry.Register(&one, full).Code() == ErrorCode::OutOfCapacity && !full.TrackedCount() &&
               !registry.Count());
    NOVA_CHECK(registry.Register(&one, a) && registry.Find<unsigned>() == &one);
    NOVA_CHECK(registry.Register(&two, b).Code() == ErrorCode::AlreadyExists);
    NOVA_CHECK(registry.Erase<unsigned>() && registry.Register(&two, b));
    a.DisposeAll();
    NOVA_CHECK(registry.Find<unsigned>() == &two);
    registry.LockForRuntime();
    NOVA_CHECK(!registry.Find<unsigned>() && registry.Register(&one, a).Code() == ErrorCode::InvalidState);
    registry.UnlockForShutdown();
    b.DisposeAll();
    b.DisposeAll();
    NOVA_CHECK(!registry.Count() && !b.TrackedCount());
    Log log;
    EffectScope scope(2);
    NOVA_CHECK(scope.Track({[](void* p) { static_cast<Log*>(p)->Append(1); }, &log}));
    NOVA_CHECK(scope.Track({[](void* p) { static_cast<Log*>(p)->Append(2); }, &log}));
    NOVA_CHECK(!scope.Track({[](void*) {}, nullptr}));
    scope.DisposeAll();
    scope.DisposeAll();
    NOVA_CHECK(log.value == 21 && scope.TrackedCount() == 0);
    return true;
}
struct Plugin final : IPlugin {
    StringView label;
    StringView dependency;
    Log* log = nullptr;
    EngineApp* app = nullptr;
    StringName event;
    unsigned fail = 0;
    unsigned id = 0;
    unsigned service = 2;
    unsigned calls = 0;
    unsigned stopped = 0;
    Plugin(StringView name, StringView dep) : label(name), dependency(dep) {}
    StringView Name() const override {
        return label;
    }
    Span<const StringView> Dependencies() const override {
        return dependency.IsEmpty() ? Span<const StringView>{} : Span<const StringView>{&dependency, 1};
    }
    Result<void> Build(PluginContext& ctx) override {
        if (app->Published()) {
            return Error{ErrorCode::InternalError};
        }
        log->Append(id);
        Result<void> status = ctx.Scope().Track({[](void* p) {
                                                     Plugin& plugin = *static_cast<Plugin*>(p);
                                                     plugin.log->Append(plugin.id + 6);
                                                 },
                                                 this});
        if (!status || id != 3) {
            return status;
        }
        status = ctx.Services().Register(&service, ctx.Scope());
        if (status && fail != 1) {
            status = ctx.SubscribeControlEvent(
                event, {[](void* p, Span<const uint8_t>) { ++static_cast<Plugin*>(p)->calls; }, this});
        }
        if (status && fail != 1 && fail != 2) {
            status = ctx.RegisterStageSystem(Stage::FixedUpdate, "test",
                                             {[](void* p, float) { ++static_cast<Plugin*>(p)->calls; }, this});
        }
        if (status && fail) {
            return Error{ErrorCode::IOError};
        }
        return status;
    }
    void Shutdown(PluginContext&) override {
        ++stopped;
        log->Append(id + 3);
    }
};

bool Modules() {
    Plugin a("A", "B");
    Plugin b("B", "A");
    Plugin c("C", "B");
    ModuleGraph graph;
    Chain chain;
    NOVA_CHECK(graph.Add(c) && graph.Add(a) && !graph.Add(a));
    NOVA_CHECK(graph.Sort(chain).Code() == ErrorCode::MissingDependency && chain.names[0] == "C" &&
               chain.names[1] == "B");
    NOVA_CHECK(graph.Add(b) && graph.Sort(chain).Code() == ErrorCode::CyclicDependency);
    NOVA_CHECK(chain.size == 3 && chain.names[0] == chain.names[2] && chain.names[0] != "C" && chain.names[1] != "C");
    Plugin root("root", {});
    Plugin leaf("leaf", "root");
    ModuleGraph forward;
    ModuleGraph reverse;
    const uint64_t id = ModuleGraph::StableId(root.Name());
    NOVA_CHECK(forward.Add(root) && forward.Add(leaf) && reverse.Add(leaf) && reverse.Add(root));
    NOVA_CHECK(forward.Sort(chain).Value().order[0] == 0 && reverse.Sort(chain).Value().order[0] == 1 &&
               ModuleGraph::StableId("root") == id);
    return true;
}
bool Rollback() {
    pal::HeadlessHost host;
    StringInternTable table(host.heap.Context());
    StringName event;
    NOVA_CHECK(table.TryIntern("test", event));
    Log log;
    Unique<EngineApp> instance = MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.headless = true});
    NOVA_CHECK(instance);
    EngineApp& app = *instance;
    NOVA_CHECK(app.Inject(host.Services()));
    Plugin* plugins[3]{};
    const StringView names[] = {"A", "B", "C"};
    for (unsigned i = 3; i > 0; --i) {
        Unique<IPlugin> owned = Own<Plugin>(names[i - 1], i > 1 ? names[i - 2] : StringView{});
        Plugin* p = static_cast<Plugin*>(owned.Get());
        plugins[i - 1] = p;
        p->id = i;
        p->app = &app;
        p->event = event;
        p->log = &log;
        NOVA_CHECK(app.AddPlugin(std::move(owned)));
    }
    for (unsigned n = 1; n <= 3; ++n) {
        log.value = 0;
        plugins[2]->fail = n;
        NOVA_CHECK(app.Initialize().Code() == ErrorCode::IOError && app.Stopped());
        // Build ABC, dispose C, then Shutdown B / dispose B and Shutdown A / dispose A.
        NOVA_CHECK(log.value == 12395847 && !app.Services() && !app.Effects() && !app.StepFixedTicks(1));
        NOVA_CHECK(plugins[2]->stopped == 0 && plugins[0]->stopped == n && plugins[1]->stopped == n);
        app.Emit(event);
        app.Shutdown();
        NOVA_CHECK(!plugins[2]->calls);
    }
    plugins[2]->fail = 0;
    log.value = 0;
    NOVA_CHECK(app.Initialize() && app.Published() && app.Services() == 1 && !app.Registry().Find<unsigned>());
    app.Emit(event);
    NOVA_CHECK(app.StepFixedTicks(1) && plugins[2]->calls == 2);
    const uint64_t token = app.Token();
    NOVA_CHECK(app.TryEnter(token));
    app.Shutdown();
    NOVA_CHECK(!app.Stopped() && !app.Published() && !app.TryEnter(token) && plugins[2]->stopped == 0 &&
               app.Services() == 1);
    NOVA_CHECK(app.Jobs().Submit({}, kTicket, Dependency::Work, nullptr).Code() == ErrorCode::InvalidState);
    app.Leave();
    app.Shutdown();
    app.Shutdown();
    app.Emit(event);
    NOVA_CHECK(app.Stopped() && !app.Effects() && !app.Services() && plugins[2]->calls == 2 &&
               plugins[2]->stopped == 1 && log.value == 123695847);
    NOVA_CHECK(app.Initialize() && !app.TryEnter(token) && app.CurrentTick() == 0);
    app.Shutdown();
    return true;
}

bool EventCounterLifecycle() {
    pal::HeadlessHost host;
    StringInternTable table(host.heap.Context());
    StringName event;
    NOVA_CHECK(table.TryIntern("event", event));
    Unique<EngineApp> instance = MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.headless = true});
    NOVA_CHECK(instance);
    EngineApp& app = *instance;
    Unique<IPlugin> plugin = Own<EventCounterPlugin>(event);
    EventCounterPlugin* counter = static_cast<EventCounterPlugin*>(plugin.Get());
    NOVA_CHECK(app.Inject(host.Services()) && app.AddPlugin(std::move(plugin)));
    NOVA_CHECK(!app.AddPlugin(Own<EventCounterPlugin>(event)) && app.Initialize());
    app.Emit(event);
    NOVA_CHECK(counter->events == 1 && app.Effects() == 2);
    app.Shutdown();
    app.Shutdown();
    app.Emit(event);
    NOVA_CHECK(counter->events == 1 && counter->shutdowns == 1 && !app.Effects() && !app.Services());
    return true;
}
struct Stages final : IPlugin {
    Log log;
    StringView Name() const override {
        return "Stages";
    }
    Result<void> Build(PluginContext& ctx) override {
        const Stage stages[] = {Stage::First,  Stage::FixedUpdate, Stage::FixedUpdate, Stage::PostUpdate,
                                Stage::Update, Stage::Extract,     Stage::Render,      Stage::Last};
        const unsigned digits[] = {1, 3, 2, 4, 5, 6, 7, 8};
        for (unsigned i = 0; i < 8; ++i) {
            entries[i] = {&log, digits[i]};
            Result<void> status = ctx.RegisterStageSystem(stages[i], "scheduled", {Run, &entries[i]}, i == 2 ? -1 : 0);
            if (!status) {
                return status;
            }
        }
        return {};
    }
    struct Item {
        Log* log;
        unsigned digit;
    };
    Item entries[8]{};
    static void Run(void* ctx, float) {
        Item& entry = *static_cast<Item*>(ctx);
        entry.log->Append(entry.digit);
    }
};
bool StageOrder() {
    pal::HeadlessHost host;
    for (bool headless : {false, true}) {
        Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.headless = headless});
        Unique<IPlugin> plugin = Own<Stages>();
        NOVA_CHECK(app && plugin);
        Stages* stages = static_cast<Stages*>(plugin.Get());
        NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(plugin)) && app->Initialize());
        NOVA_CHECK(app->StepFixedTicks(1) && stages->log.value == (headless ? 123458u : 12345678u));
        stages->log.value = 0;
        NOVA_CHECK(app->StepFixedTicks(0) && stages->log.value == (headless ? 58u : 5678u));
        app->Shutdown();
    }
    NOVA_CHECK(host.heap.ActiveCount() == 0);
    return true;
}
bool Shell() {
    const uint32_t inputs[] = {2, 7, 12};
    Record output[3]{};
    NOVA_CHECK(Replay({inputs, 3}, {output, 2}).Code() == ErrorCode::BufferTooSmall);
    NOVA_CHECK(Replay({inputs, 3}, {output, 3}, true).Code() == ErrorCode::Canceled && !output[0].tick);
    for (unsigned i = 0; i < 8; ++i) {
        NOVA_CHECK(Replay({inputs, 3}, {output, 3}));
        NOVA_CHECK(output[0].state == 3 && output[1].state == 107 && output[2].state == 3544 && output[2].tick == 3);
    }
    return true;
}
} // namespace
int main() {
    unsigned passed = 0;
    const auto run = [&passed](const char* name, bool result) {
        if (result) {
            ++passed;
        } else {
            fprintf(stderr, "failed %s\n", name);
        }
        return result;
    };
    if (!run("PAL-01/02/05", Platform()) || !run("PAL-03/04", Files()) || !run("JOB-01/02", Graphs()) ||
        !run("JOB-05/06 inline", Dependencies(0)) || !run("JOB-03/07/08/09 inline", Chunks(0)) ||
        !run("JOB-04/05/06 host", Dependencies(3)) || !run("JOB-03/07/08/09 host", Chunks(3)) ||
        !run("KERN-01/02", Modules()) || !run("KERN-03/04", Registry()) || !run("KERN-05/06", Rollback()) ||
        !run("KERN-07", EventCounterLifecycle()) || !run("HEAD-01/02", Shell()) || !run("stage order", StageOrder())) {
        return 1;
    }
#if NOVA_POOL_TEST
    if (!run("JOB-04/07/08 contention", OutOfOrder()) || !Measure(0) || !Measure(3)) {
        return 1;
    }
#endif
    fprintf(stderr, "PASS groups=%u\n", passed);
    return 0;
}
