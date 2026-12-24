#include "runner.hpp"
#include <atomic>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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
    NOVA_CHECK(chain.names[0] == "B" && chain.names[1] == "A" && chain.names[2] == "B");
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
#if defined(_MSC_VER)
    (void)timespec_get(&time, TIME_UTC);
#else
    clock_gettime(CLOCK_MONOTONIC, &time);
#endif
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

bool ApproxF(float a, float b, float eps = 1e-5f) {
    return fabsf(a - b) <= eps;
}
bool ApproxD(double a, double b, double eps = 1e-9) {
    return fabs(a - b) <= eps;
}

struct ClockObserverPlugin final : IPlugin {
    EngineApp* app = nullptr;
    FrameTimeView lastUpdateTime{};
    unsigned updateCalls = 0;
    unsigned fixedCalls = 0;
    StringView Name() const override {
        return "ClockObserver";
    }
    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterStageSystem(
            Stage::FixedUpdate, "clock_fixed",
            {[](void* p, float) { ++static_cast<ClockObserverPlugin*>(p)->fixedCalls; }, this});
        if (!r) {
            return r;
        }
        return ctx.RegisterStageSystem(
            Stage::Update, "clock_update",
            {[](void* p, float) {
                 ClockObserverPlugin& self = *static_cast<ClockObserverPlugin*>(p);
                 ++self.updateCalls;
                 self.lastUpdateTime = self.app->CurrentFrameTime();
             },
             this});
    }
};

bool FourClockDomains() {
    pal::HeadlessHost host;
    EngineConfig cfg{};
    cfg.fixedDeltaSeconds = 0.125;
    cfg.maxFrameDelta = 0.25;
    cfg.maxSubSteps = 4;
    cfg.headless = true;

    Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
    Unique<IPlugin> plugin = Own<ClockObserverPlugin>();
    NOVA_CHECK(app && plugin);
    ClockObserverPlugin* obs = static_cast<ClockObserverPlugin*>(plugin.Get());
    obs->app = app.Get();
    NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(plugin)) && app->Initialize());

    // Substep remainder: 0.0625 / 0.125 => alpha 0.5, 0 fixed steps.
    NOVA_CHECK(app->Tick(0.0625));
    NOVA_CHECK(app->CurrentTick() == 0 && obs->fixedCalls == 0 && obs->updateCalls == 1);
    NOVA_CHECK(ApproxF(app->InterpolationAlpha(), 0.5f));
    NOVA_CHECK(ApproxD(obs->lastUpdateTime.fixedDt, 0.125) && ApproxF(obs->lastUpdateTime.visualDt, 0.0625f) &&
               ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.0625f) &&
               ApproxF(obs->lastUpdateTime.interpolationAlpha, 0.5f));

    // Advance across boundary: 0.0625 + 0.09375 = 0.15625 => 1 step, remainder 0.03125 => alpha 0.25.
    NOVA_CHECK(app->Tick(0.09375));
    NOVA_CHECK(app->CurrentTick() == 1 && obs->fixedCalls == 1 && ApproxF(app->InterpolationAlpha(), 0.25f));
    NOVA_CHECK(ApproxF(obs->lastUpdateTime.visualDt, 0.09375f) &&
               ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.09375f) &&
               ApproxF(obs->lastUpdateTime.interpolationAlpha, 0.25f));

    // Clamped long frame: 1.0s clamped to 0.25s => +2 steps, alpha stays 0.25.
    NOVA_CHECK(app->Tick(1.0));
    NOVA_CHECK(app->CurrentTick() == 3 && ApproxF(app->InterpolationAlpha(), 0.25f));
    NOVA_CHECK(ApproxF(obs->lastUpdateTime.visualDt, 0.25f) && ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.25f));

    // Paused: simulation frozen (visualDt == 0, alpha == 0), uiUnscaledDt stays > 0 (clamped to maxFrameDelta).
    host.NotifyPause(true);
    NOVA_CHECK(app->Tick(0.05));
    NOVA_CHECK(app->CurrentTick() == 3 && app->PendingBacklogTicks() == 0);
    NOVA_CHECK(ApproxF(app->InterpolationAlpha(), 0.0f));
    NOVA_CHECK(ApproxF(obs->lastUpdateTime.visualDt, 0.0f) && ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.05f) &&
               ApproxF(obs->lastUpdateTime.interpolationAlpha, 0.0f));

    NOVA_CHECK(app->Tick(1.0));
    NOVA_CHECK(app->CurrentTick() == 3 && ApproxF(obs->lastUpdateTime.visualDt, 0.0f) &&
               ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.25f));

    // First realtime frame after resume: suppressed simulation, uiUnscaledDt still > 0.
    host.NotifyPause(false);
    NOVA_CHECK(app->Tick(0.05));
    NOVA_CHECK(app->CurrentTick() == 3 && app->LastFrameReport().suppressed);
    NOVA_CHECK(ApproxF(obs->lastUpdateTime.visualDt, 0.0f) && ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.05f));

    // Next realtime frame resumes normal simulation.
    NOVA_CHECK(app->Tick(0.125));
    NOVA_CHECK(app->CurrentTick() == 4 && !app->LastFrameReport().suppressed &&
               ApproxF(obs->lastUpdateTime.visualDt, 0.125f) && ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.125f) &&
               ApproxF(app->InterpolationAlpha(), 0.0f));

    // Exact StepFixedTicks: visualDt == 0, uiUnscaledDt == 0, fixedDt == 0.125.
    NOVA_CHECK(app->StepFixedTicks(1));
    NOVA_CHECK(app->CurrentTick() == 5 && ApproxD(obs->lastUpdateTime.fixedDt, 0.125) &&
               ApproxF(obs->lastUpdateTime.visualDt, 0.0f) && ApproxF(obs->lastUpdateTime.uiUnscaledDt, 0.0f));

    app->Shutdown();
    app.Reset();
    NOVA_CHECK(host.heap.ActiveCount() == 0);
    return true;
}

struct FailStopPlugin final : IPlugin {
    EngineApp* app = nullptr;
    uint64_t failOnAttempt = 0;
    Stage failStage = Stage::FixedUpdate;
    bool shutdownOnFail = false;
    bool shutdownInCommit = false;
    bool abortInCommitObserved = false;
    uint32_t committedState = 0;
    uint32_t candidateState = 0;
    uint32_t trace[16]{};
    unsigned traceCount = 0;
    unsigned commitCalls = 0;
    unsigned rollbackCalls = 0;
    unsigned updateCalls = 0;
    unsigned lastCalls = 0;
    uint64_t lastRollbackTick = 0;
    Stage lastRollbackStage = Stage::First;
    Error lastRollbackError{};

    StringView Name() const override {
        return "FailStop";
    }
    Result<void> Build(PluginContext& ctx) override {
        Result<void> r = ctx.RegisterStageSystem(Stage::First, "fs_first", {OnFirst, this});
        if (r) {
            r = ctx.RegisterStageSystem(Stage::FixedUpdate, "fs_fixed", {OnFixed, this});
        }
        if (r) {
            r = ctx.RegisterStageSystem(Stage::PostUpdate, "fs_post", {OnPost, this});
        }
        if (r) {
            r = ctx.RegisterStageSystem(Stage::Update, "fs_update", {OnUpdate, this});
        }
        if (r) {
            r = ctx.RegisterStageSystem(Stage::Last, "fs_last", {OnLast, this});
        }
        if (r) {
            r = ctx.RegisterFixedStepCommit({OnCommit, this}, {OnRollback, this});
        }
        return r;
    }
    static void MaybeFail(FailStopPlugin& self, Stage stage) {
        if (!self.shutdownInCommit && self.failOnAttempt != 0 && self.app->CurrentTick() == self.failOnAttempt &&
            self.failStage == stage) {
            if (self.shutdownOnFail) {
                self.app->Shutdown();
            } else {
                self.app->AbortFrame(Error{ErrorCode::IOError, "FailStop", "injected"});
                // Second AbortFrame must NOT overwrite first error.
                self.app->AbortFrame(Error{ErrorCode::InternalError, "FailStop", "second"});
            }
        }
    }
    static void OnFirst(void* p, float) {
        FailStopPlugin& self = *static_cast<FailStopPlugin*>(p);
        self.candidateState = self.committedState * 31u + static_cast<uint32_t>(self.app->CurrentTick()) * 7u + 3u;
        MaybeFail(self, Stage::First);
    }
    static void OnFixed(void* p, float) {
        FailStopPlugin& self = *static_cast<FailStopPlugin*>(p);
        self.candidateState ^= (static_cast<uint32_t>(self.app->CurrentTick()) * 131u);
        MaybeFail(self, Stage::FixedUpdate);
    }
    static void OnPost(void* p, float) {
        FailStopPlugin& self = *static_cast<FailStopPlugin*>(p);
        self.candidateState += 19u;
        MaybeFail(self, Stage::PostUpdate);
    }
    static void OnCommit(void* p, uint64_t tick) {
        FailStopPlugin& self = *static_cast<FailStopPlugin*>(p);
        if (!self.app->InCommitBoundary()) {
            self.abortInCommitObserved = true;
        }
        // AbortFrame inside commit boundary must be ignored.
        self.app->AbortFrame(Error{ErrorCode::InternalError, "FailStop", "ignored"});
        self.committedState = self.candidateState;
        if (self.traceCount < 16) {
            self.trace[self.traceCount++] = self.committedState;
        }
        ++self.commitCalls;
        if (self.shutdownInCommit && tick == self.failOnAttempt) {
            self.app->Shutdown();
        }
    }
    static void OnRollback(void* p, uint64_t committedTick, Stage stage, Error err) {
        FailStopPlugin& self = *static_cast<FailStopPlugin*>(p);
        self.candidateState = self.committedState;
        self.lastRollbackTick = committedTick;
        self.lastRollbackStage = stage;
        self.lastRollbackError = err;
        ++self.rollbackCalls;
    }
    static void OnUpdate(void* p, float) {
        ++static_cast<FailStopPlugin*>(p)->updateCalls;
    }
    static void OnLast(void* p, float) {
        ++static_cast<FailStopPlugin*>(p)->lastCalls;
    }
};

uint64_t RunRateDeterminism(double displayDt, unsigned frames, uint32_t* outTrace, unsigned& outCount) {
    pal::HeadlessHost host;
    EngineConfig cfg{};
    cfg.fixedDeltaSeconds = 1.0 / 60.0;
    cfg.maxFrameDelta = 0.25;
    cfg.maxSubSteps = 4;
    cfg.headless = true;

    Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
    Unique<IPlugin> plugin = Own<FailStopPlugin>();
    if (!app || !plugin) {
        return 0;
    }
    FailStopPlugin* sim = static_cast<FailStopPlugin*>(plugin.Get());
    sim->app = app.Get();
    if (!app->Inject(host.Services()) || !app->AddPlugin(std::move(plugin)) || !app->Initialize()) {
        return 0;
    }
    for (unsigned f = 0; f < frames; ++f) {
        if (!app->Tick(displayDt)) {
            return 0;
        }
    }
    outCount = sim->traceCount;
    for (unsigned i = 0; i < sim->traceCount; ++i) {
        outTrace[i] = sim->trace[i];
    }
    const uint64_t hash = Fnv1a64(sim->trace, sim->traceCount * sizeof(uint32_t));
    app->Shutdown();
    return hash;
}

bool FixedStepFailStopAndDeterminism() {
    // 1) Reference fault-free 3-step trajectory.
    uint32_t refTrace[16]{};
    uint64_t refHash = 0;
    {
        pal::HeadlessHost host;
        EngineConfig cfg{.fixedDeltaSeconds = 0.01, .maxFrameDelta = 0.25, .maxSubSteps = 4, .headless = true};
        Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
        Unique<IPlugin> owned = Own<FailStopPlugin>();
        NOVA_CHECK(app && owned);
        FailStopPlugin* sim = static_cast<FailStopPlugin*>(owned.Get());
        sim->app = app.Get();
        NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(owned)) && app->Initialize());
        NOVA_CHECK(app->Tick(0.03));
        NOVA_CHECK(app->CurrentTick() == 3 && app->CommittedTick() == 3 && sim->commitCalls == 3 &&
                   sim->rollbackCalls == 0 && !sim->abortInCommitObserved && sim->updateCalls == 1 &&
                   sim->lastCalls == 1);
        memcpy(refTrace, sim->trace, sizeof(refTrace));
        refHash = Fnv1a64(refTrace, 3 * sizeof(uint32_t));
        app->Shutdown();
    }

    // 2) Inject failure at step 1, 2, 3 across First, FixedUpdate, PostUpdate -> verify fail-stop + Tick(0) recovery.
    const Stage stages[] = {Stage::First, Stage::FixedUpdate, Stage::PostUpdate};
    for (Stage failStage : stages) {
        for (uint64_t failAt = 1; failAt <= 3; ++failAt) {
            pal::HeadlessHost host;
            EngineConfig cfg{.fixedDeltaSeconds = 0.01, .maxFrameDelta = 0.25, .maxSubSteps = 4, .headless = true};
            Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
            Unique<IPlugin> owned = Own<FailStopPlugin>();
            NOVA_CHECK(app && owned);
            FailStopPlugin* sim = static_cast<FailStopPlugin*>(owned.Get());
            sim->app = app.Get();
            sim->failOnAttempt = failAt;
            sim->failStage = failStage;
            NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(owned)) && app->Initialize());

            const Result<void> failed = app->Tick(0.03);
            NOVA_CHECK(!failed && failed.Code() == ErrorCode::IOError);
            NOVA_CHECK(app->CurrentTick() == failAt - 1 && app->CommittedTick() == failAt - 1);
            NOVA_CHECK(sim->commitCalls == failAt - 1 && sim->rollbackCalls == 1);
            NOVA_CHECK(sim->lastRollbackTick == failAt - 1 && sim->lastRollbackStage == failStage &&
                       sim->lastRollbackError.code == ErrorCode::IOError);
            NOVA_CHECK(sim->updateCalls == 0 && sim->lastCalls == 0);
            const FrameReport& rep = app->LastFrameReport();
            NOVA_CHECK(rep.hasError && rep.committedSteps == failAt - 1 && rep.failedStage == failStage &&
                       rep.failedAttemptTick == failAt && rep.endTick == failAt - 1 && rep.substepDroppedTicks == 0 &&
                       rep.endAccumulatorTicks == (3 - (failAt - 1)) * app->FixedStepTicks());

            // Clear fault and drain preserved backlog with Tick(0.0).
            sim->failOnAttempt = 0;
            NOVA_CHECK(app->Tick(0.0));
            NOVA_CHECK(app->CurrentTick() == 3 && app->CommittedTick() == 3 && app->PendingBacklogTicks() == 0);
            NOVA_CHECK(sim->traceCount == 3 && Fnv1a64(sim->trace, 3 * sizeof(uint32_t)) == refHash);
            app->Shutdown();
            app.Reset();
            NOVA_CHECK(host.heap.ActiveCount() == 0);
        }
    }

    // 3) StepFixedTicks(3) fail-stop at step 2 + exact retry StepFixedTicks(2).
    {
        pal::HeadlessHost host;
        EngineConfig cfg{.fixedDeltaSeconds = 0.01, .maxFrameDelta = 0.25, .maxSubSteps = 4, .headless = true};
        Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
        Unique<IPlugin> owned = Own<FailStopPlugin>();
        NOVA_CHECK(app && owned);
        FailStopPlugin* sim = static_cast<FailStopPlugin*>(owned.Get());
        sim->app = app.Get();
        sim->failOnAttempt = 2;
        sim->failStage = Stage::FixedUpdate;
        NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(owned)) && app->Initialize());
        const Result<void> failed = app->StepFixedTicks(3);
        NOVA_CHECK(!failed && failed.Code() == ErrorCode::IOError && app->CurrentTick() == 1 &&
                   app->LastFrameReport().committedSteps == 1 && app->LastFrameReport().failedAttemptTick == 2);
        sim->failOnAttempt = 0;
        NOVA_CHECK(app->StepFixedTicks(2) && app->CurrentTick() == 3 &&
                   Fnv1a64(sim->trace, 3 * sizeof(uint32_t)) == refHash);
        app->Shutdown();
    }

    // 4) Shutdown mid-step rolls back incomplete step; Shutdown inside onCommit defers until commit completes.
    {
        pal::HeadlessHost host;
        EngineConfig cfg{.fixedDeltaSeconds = 0.01, .maxFrameDelta = 0.25, .maxSubSteps = 4, .headless = true};
        Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
        Unique<IPlugin> owned = Own<FailStopPlugin>();
        NOVA_CHECK(app && owned);
        FailStopPlugin* sim = static_cast<FailStopPlugin*>(owned.Get());
        sim->app = app.Get();
        sim->failOnAttempt = 2;
        sim->failStage = Stage::FixedUpdate;
        sim->shutdownOnFail = true;
        NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(owned)) && app->Initialize());
        const Result<void> res = app->StepFixedTicks(3);
        NOVA_CHECK(!res && res.Code() == ErrorCode::Canceled && app->CurrentTick() == 1 && sim->commitCalls == 1 &&
                   sim->rollbackCalls == 1 && sim->lastRollbackError.code == ErrorCode::Canceled && !app->Published());
        app->Shutdown();
        NOVA_CHECK(app->Stopped());
    }
    {
        pal::HeadlessHost host;
        EngineConfig cfg{.fixedDeltaSeconds = 0.01, .maxFrameDelta = 0.25, .maxSubSteps = 4, .headless = true};
        Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
        Unique<IPlugin> owned = Own<FailStopPlugin>();
        NOVA_CHECK(app && owned);
        FailStopPlugin* sim = static_cast<FailStopPlugin*>(owned.Get());
        sim->app = app.Get();
        sim->failOnAttempt = 2;
        sim->shutdownInCommit = true;
        NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(owned)) && app->Initialize());
        const Result<void> res = app->StepFixedTicks(3);
        NOVA_CHECK(!res && res.Code() == ErrorCode::Canceled && app->CurrentTick() == 2 && app->CommittedTick() == 2 &&
                   sim->commitCalls == 2 && sim->rollbackCalls == 0 && !app->Published());
        app->Shutdown();
        NOVA_CHECK(app->Stopped());
    }

    // 5) Substep clamp & drop accounting (docs/kernel.md §3.4: h=10ms, L=95ms, maxSubSteps=4, d=120ms).
    {
        pal::HeadlessHost host;
        EngineConfig cfg{.fixedDeltaSeconds = 0.01, .maxFrameDelta = 0.095, .maxSubSteps = 4, .headless = true};
        Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), cfg);
        NOVA_CHECK(app && app->Inject(host.Services()) && app->Initialize());
        NOVA_CHECK(app->Tick(0.12));
        NOVA_CHECK(app->CurrentTick() == 4 && ApproxD(app->DroppedBacklogSeconds(), 0.075) &&
                   ApproxD(app->PendingBacklogSeconds(), 0.005) && ApproxF(app->InterpolationAlpha(), 0.5f));
        NOVA_CHECK(app->Tick(0.005));
        NOVA_CHECK(app->CurrentTick() == 5 && app->PendingBacklogTicks() == 0 &&
                   ApproxF(app->InterpolationAlpha(), 0.0f));
        app->Shutdown();
    }

    // 6) Multi-rate determinism: 30 Hz, 60 Hz, 120 Hz over 0.2s must produce identical 12-tick traces.
    uint32_t trace30[16]{};
    uint32_t trace60[16]{};
    uint32_t trace120[16]{};
    unsigned count30 = 0;
    unsigned count60 = 0;
    unsigned count120 = 0;
    const uint64_t h30 = RunRateDeterminism(1.0 / 30.0, 6, trace30, count30);
    const uint64_t h60 = RunRateDeterminism(1.0 / 60.0, 12, trace60, count60);
    const uint64_t h120 = RunRateDeterminism(1.0 / 120.0, 24, trace120, count120);
    NOVA_CHECK(count30 == 12 && count60 == 12 && count120 == 12);
    NOVA_CHECK(h30 != 0 && h30 == h60 && h60 == h120);
    NOVA_CHECK(memcmp(trace30, trace60, 12 * sizeof(uint32_t)) == 0 &&
               memcmp(trace60, trace120, 12 * sizeof(uint32_t)) == 0);
    return true;
}

struct HighCapPlugin final : IPlugin {
    StringName eventId;
    unsigned stageCalls = 0;
    unsigned eventCalls = 0;
    explicit HighCapPlugin(StringName id) : eventId(id) {}
    StringView Name() const override {
        return "HighCap";
    }
    Result<void> Build(PluginContext& ctx) override {
        for (unsigned i = 0; i < 32; ++i) {
            Result<void> r = ctx.RegisterStageSystem(
                Stage::FixedUpdate, "hc_stage",
                {[](void* p, float) { ++static_cast<HighCapPlugin*>(p)->stageCalls; }, this},
                static_cast<int32_t>(i));
            if (!r) {
                return r;
            }
        }
        for (unsigned i = 0; i < 32; ++i) {
            Result<void> r = ctx.SubscribeControlEvent(
                eventId, {[](void* p, Span<const uint8_t>) { ++static_cast<HighCapPlugin*>(p)->eventCalls; }, this});
            if (!r) {
                return r;
            }
        }
        return {};
    }
};

struct HighCapExtraPlugin final : IPlugin {
    StringView label;
    StringName eventId;
    unsigned stageCalls = 0;
    unsigned eventCalls = 0;
    HighCapExtraPlugin(StringView name, StringName id) : label(name), eventId(id) {}
    StringView Name() const override {
        return label;
    }
    Result<void> Build(PluginContext& ctx) override {
        for (unsigned i = 0; i < 40; ++i) {
            Result<void> r = ctx.RegisterStageSystem(
                Stage::FixedUpdate, "hc_extra",
                {[](void* p, float) { ++static_cast<HighCapExtraPlugin*>(p)->stageCalls; }, this});
            if (!r) {
                return r;
            }
        }
        for (unsigned i = 0; i < 24; ++i) {
            Result<void> r = ctx.SubscribeControlEvent(
                eventId,
                {[](void* p, Span<const uint8_t>) { ++static_cast<HighCapExtraPlugin*>(p)->eventCalls; }, this});
            if (!r) {
                return r;
            }
        }
        return {};
    }
};

struct RangeCtx {
    uint32_t* out = nullptr;
    unsigned failAtChunk = UINT32_MAX;
    uint32_t customPos = 0;
    static Result<void> Run(void* ptr, Chunk c) {
        RangeCtx& ctx = *static_cast<RangeCtx*>(ptr);
        const unsigned chunkIdx = c.start / (c.count ? c.count : 1u);
        if (ctx.failAtChunk != UINT32_MAX && chunkIdx == ctx.failAtChunk) {
            Error err{ErrorCode::IOError, "Range", "fail"};
            err.position = ctx.customPos;
            return err;
        }
        for (unsigned i = 0; i < c.count; ++i) {
            const unsigned idx = c.start + i;
            ctx.out[idx] = idx * 29u + 7u;
        }
        return {};
    }
};

bool KernelCapacityAndParallelForRange() {
    // 1) EffectScope 64-slot default capacity + LIFO verification.
    {
        EffectScope scope;
        NOVA_CHECK(EffectScope::kDefaultCapacity == 64 && scope.Capacity() == 64);
        unsigned order[64]{};
        unsigned pos = 0;
        struct Item {
            unsigned* order;
            unsigned* pos;
            unsigned id;
        };
        Item items[65]{};
        for (unsigned i = 0; i < 64; ++i) {
            items[i] = {order, &pos, i + 1u};
            NOVA_CHECK(scope.Track({[](void* p) {
                                        Item& it = *static_cast<Item*>(p);
                                        it.order[(*it.pos)++] = it.id;
                                    },
                                    &items[i]}));
        }
        // Callback validity depends on the function. A stateless cleanup needs no context.
        NOVA_CHECK(scope.Track({}).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(scope.Track({[](void*) {}, nullptr}).Code() == ErrorCode::OutOfCapacity);
        NOVA_CHECK(scope.Track({[](void*) {}, &items[64]}).Code() == ErrorCode::OutOfCapacity);
        scope.DisposeAll();
        NOVA_CHECK(pos == 64 && order[0] == 64 && order[63] == 1);
        NOVA_CHECK(scope.Track({[](void*) {}, nullptr}).IsOk());
        NOVA_CHECK(scope.TrackedCount() == 1);
        scope.DisposeAll();
        NOVA_CHECK(scope.TrackedCount() == 0);
    }

    // 2) ServiceRegistry host-injected allocator vs inline fallback.
    {
        HeapAllocator heap;
        ServiceRegistry injected(heap.Context());
        NOVA_CHECK(injected.HasInjectedAllocator());
        EffectScope scope;
        int svc = 42;
        NOVA_CHECK(injected.Register(&svc, scope) && injected.Find<int>() == &svc && injected.Count() == 1);
        scope.DisposeAll();
        NOVA_CHECK(injected.Count() == 0);
        injected.Release();
        NOVA_CHECK(heap.ActiveCount() == 0);
    }

    // 3) EngineApp 256-slot stage & event tables (> 64 registrations across plugins) + zero leaks.
    {
        pal::HeadlessHost host;
        {
            StringInternTable names(host.heap.Context());
            StringName ev;
            NOVA_CHECK(names.TryIntern("HighCapEv", ev));
            Unique<EngineApp> app = MakeUnique<EngineApp>(host.heap.Context(), EngineConfig{.headless = true});
            Unique<IPlugin> p1 = Own<HighCapPlugin>(ev);
            Unique<IPlugin> p2 = Own<HighCapExtraPlugin>("HighCap2", ev);
            Unique<IPlugin> p3 = Own<HighCapExtraPlugin>("HighCap3", ev);
            NOVA_CHECK(app && p1 && p2 && p3);
            HighCapPlugin* s1 = static_cast<HighCapPlugin*>(p1.Get());
            HighCapExtraPlugin* s2 = static_cast<HighCapExtraPlugin*>(p2.Get());
            HighCapExtraPlugin* s3 = static_cast<HighCapExtraPlugin*>(p3.Get());
            NOVA_CHECK(app->Inject(host.Services()) && app->AddPlugin(std::move(p1)) && app->AddPlugin(std::move(p2)) &&
                       app->AddPlugin(std::move(p3)) && app->Initialize());
            app->Emit(ev);
            NOVA_CHECK(app->StepFixedTicks(1));
            NOVA_CHECK(s1->stageCalls == 32 && s2->stageCalls == 40 && s3->stageCalls == 40);
            NOVA_CHECK(s1->eventCalls == 32 && s2->eventCalls == 24 && s3->eventCalls == 24);
            app->Shutdown();
            app.Reset();
        }
        NOVA_CHECK(host.heap.ActiveCount() == 0 && host.heap.ActiveBytes() == 0);
    }

    // 4) jobs::ParallelForRange: empty, deterministic across grains, 0 inline heap allocs, error.position preserved.
    {
        HeapAllocator heap;
        JobSystem jobs;
        NOVA_CHECK(jobs.Start(heap.Context(), 0));
        FixedArray<uint32_t, 513> refOut;
        FixedArray<uint32_t, 513> curOut;
        RangeCtx ctx{refOut.Data()};
        NOVA_CHECK(ParallelForRange(jobs, kTicket, 0, RangeCtx::Run, &ctx, 64));

        const uint64_t allocsBefore = heap.TotalAllocationCount();
        NOVA_CHECK(ParallelForRange(jobs, kTicket, 513, RangeCtx::Run, &ctx, 256));
        NOVA_CHECK(heap.TotalAllocationCount() == allocsBefore);
        for (unsigned i = 0; i < 513; ++i) {
            NOVA_CHECK(refOut[i] == i * 29u + 7u);
        }
        for (unsigned grain : {16u, 64u, 128u}) {
            curOut.Fill(0);
            RangeCtx gctx{curOut.Data()};
            NOVA_CHECK(ParallelForRange(jobs, kTicket, 513, RangeCtx::Run, &gctx, grain));
            NOVA_CHECK(memcmp(refOut.Data(), curOut.Data(), sizeof(refOut)) == 0);
        }
        // Preserve non-zero error.position.
        RangeCtx failCtx{curOut.Data(), 2, 777};
        Result<void> failRes = ParallelForRange(jobs, kTicket, 513, RangeCtx::Run, &failCtx, 64);
        NOVA_CHECK(!failRes && failRes.Code() == ErrorCode::IOError && failRes.GetError().position == 777);
        // Zero error.position defaults to failing global chunk index.
        RangeCtx defPosCtx{curOut.Data(), 3, 0};
        Result<void> defRes = ParallelForRange(jobs, kTicket, 513, RangeCtx::Run, &defPosCtx, 64);
        NOVA_CHECK(!defRes && defRes.Code() == ErrorCode::IOError && defRes.GetError().position == 3);
    }
    return true;
}

bool HeadlessCliConfigAndReportHardening() {
    HeapAllocator heap;
    const AllocatorContext alloc = heap.Context();

    // 1) Replay boundary guards: empty inputs, null-clamped spans (ARR-01), zero leaks.
    {
        NOVA_CHECK(Replay({}, {}).IsOk());
        Record out[2]{};
        const uint32_t in[2] = {5u, 9u};
        NOVA_CHECK(Replay(Span<const uint32_t>{nullptr, 2u}, {out, 2u}).IsOk() && out[0].tick == 0u);
        NOVA_CHECK(Replay({in, 2u}, Span<Record>{nullptr, 2u}).Code() == ErrorCode::BufferTooSmall);
    }

    // 2) CLI parsing valid combinations (both --flag value and --flag=value).
    {
        const char* argvOk[] = {"nova_headless",
                                "--ticks",
                                "12",
                                "--fixed-dt=0.0125",
                                "--max-frame-dt",
                                "0.25",
                                "--max-substeps=8",
                                "--workers",
                                "0",
                                "--manifest=user://manifest.json"};
        Result<RunConfig> cfg = ParseCliArgs(10, argvOk, alloc);
        NOVA_CHECK(cfg.IsOk());
        NOVA_CHECK(cfg.Value().ticks == 12u && ApproxD(cfg.Value().fixedDeltaSeconds, 0.0125));
        NOVA_CHECK(ApproxD(cfg.Value().maxFrameDelta, 0.25) && cfg.Value().maxSubSteps == 8u &&
                   cfg.Value().workers == 0u);
        NOVA_CHECK(cfg.Value().hasManifestPath && strcmp(cfg.Value().manifestPath, "user://manifest.json") == 0);
        NOVA_CHECK(!cfg.Value().cancelStartup);
    }

    // 3) CLI parsing edge cases: negative/zero/huge tick counts, NaN/Inf fixed dt, invalid manifest paths, bad argv.
    {
        NOVA_CHECK(ParseCliArgs(-1, nullptr, alloc).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ParseCliArgs(2, nullptr, alloc).Code() == ErrorCode::InvalidArgument);
        const char* nullElem[] = {"nova_headless", nullptr};
        NOVA_CHECK(ParseCliArgs(2, nullElem, alloc).Code() == ErrorCode::InvalidArgument);
        NOVA_CHECK(ParseCliArgs(0, nullptr, AllocatorContext{}).Code() == ErrorCode::InvalidArgument);

        const char* badTicks[] = {"0", "-1", "-999", "1000001", "4294967296", "99999999999999999999",
                                  "01", "+5", "10abc", "", "nan"};
        for (const char* v : badTicks) {
            const char* argv[] = {"nova_headless", "--ticks", v};
            NOVA_CHECK(ParseCliArgs(3, argv, alloc).Code() == ErrorCode::InvalidArgument);
        }

        const char* badFixedDt[] = {"nan", "NaN", "-nan", "inf", "Inf", "-inf", "infinity",
                                    "0", "0.0", "-0.016", "+0.016", "1.0001", "2.0", "1e309",
                                    "0x1p-4", "0.016s", " 0.016", ""};
        for (const char* v : badFixedDt) {
            const char* argv[] = {"nova_headless", "--fixed-dt", v};
            NOVA_CHECK(ParseCliArgs(3, argv, alloc).Code() == ErrorCode::InvalidArgument);
        }

        const char* badMaxFrameDt[] = {"nan", "inf", "-1", "0", "3600.1", "abc"};
        for (const char* v : badMaxFrameDt) {
            const char* argv[] = {"nova_headless", "--max-frame-dt", v};
            NOVA_CHECK(ParseCliArgs(3, argv, alloc).Code() == ErrorCode::InvalidArgument);
        }

        const char* badWorkers[] = {"-1", "9", "100", "auto", "01"};
        for (const char* v : badWorkers) {
            const char* argv[] = {"nova_headless", "--workers", v};
            NOVA_CHECK(ParseCliArgs(3, argv, alloc).Code() == ErrorCode::InvalidArgument);
        }

        const char* badSubsteps[] = {"0", "-1", "257", "abc"};
        for (const char* v : badSubsteps) {
            const char* argv[] = {"nova_headless", "--max-substeps", v};
            NOVA_CHECK(ParseCliArgs(3, argv, alloc).Code() == ErrorCode::InvalidArgument);
        }

        const char* badManifests[] = {"",
                                      "../manifest.json",
                                      "res://../manifest.json",
                                      "/etc/passwd",
                                      "C:/manifest.json",
                                      "res://a//b.json",
                                      "user://a\\b.json",
                                      "user://",
                                      "res://a/./"};
        for (const char* p : badManifests) {
            const char* argv[] = {"nova_headless", "--manifest", p};
            NOVA_CHECK(!ParseCliArgs(3, argv, alloc).IsOk());
        }

        char oversizedManifest[300]{};
        memcpy(oversizedManifest, "user://", 7u);
        memset(oversizedManifest + 7u, 'a', 260u);
        oversizedManifest[267u] = '\0';
        const char* argvOver[] = {"nova_headless", "--manifest", oversizedManifest};
        NOVA_CHECK(ParseCliArgs(3, argvOver, alloc).Code() == ErrorCode::InvalidArgument);

        // Missing value, duplicate flags, unknown flag, positional arg.
        const char* missingVal[] = {"nova_headless", "--ticks"};
        NOVA_CHECK(ParseCliArgs(2, missingVal, alloc).Code() == ErrorCode::InvalidArgument);
        const char* dupTicks[] = {"nova_headless", "--ticks", "3", "--ticks", "4"};
        NOVA_CHECK(ParseCliArgs(5, dupTicks, alloc).Code() == ErrorCode::InvalidArgument);
        const char* unknownFlag[] = {"nova_headless", "--bogus", "1"};
        NOVA_CHECK(ParseCliArgs(3, unknownFlag, alloc).Code() == ErrorCode::InvalidArgument);
        const char* positional[] = {"nova_headless", "extra.json"};
        NOVA_CHECK(ParseCliArgs(2, positional, alloc).Code() == ErrorCode::InvalidArgument);
    }

    // 4) Programmatic ValidateConfig with IEEE NaN / +Inf / -Inf / 0 / huge values.
    {
        const double nanVal = strtod("nan", nullptr);
        const double infVal = strtod("inf", nullptr);
        RunConfig bad{};
        bad.ticks = 0u;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad = RunConfig{};
        bad.ticks = kMaxHeadlessTicks + 1u;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad = RunConfig{};
        bad.fixedDeltaSeconds = nanVal;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad.fixedDeltaSeconds = infVal;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad.fixedDeltaSeconds = -infVal;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad.fixedDeltaSeconds = 0.0;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad = RunConfig{};
        bad.maxFrameDelta = nanVal;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad.maxFrameDelta = infVal;
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
        bad = RunConfig{};
        bad.hasManifestPath = true;
        memset(bad.manifestPath, 'x', sizeof(bad.manifestPath)); // Unterminated buffer.
        NOVA_CHECK(ValidateConfig(bad, alloc).Code() == ErrorCode::InvalidArgument);
    }

    // 5) Configured execution: deterministic exit codes, missing/empty/valid manifest, cancel, 0 leaks.
    {
        RunConfig badCfg{};
        badCfg.ticks = 0u;
        const RunReport badRep = ExecuteConfiguredRun(badCfg);
        NOVA_CHECK(badRep.exitCode == ExitCode::InvalidConfig && badRep.activeAllocations == 0u &&
                   badRep.activeBytes == 0u);

        pal::HeadlessHost host;
        RunConfig missingCfg{};
        missingCfg.ticks = 4u;
        missingCfg.hasManifestPath = true;
        memcpy(missingCfg.manifestPath, "user://missing.json", 20u);
        const RunReport missRep = ExecuteConfiguredRun(missingCfg, &host);
        NOVA_CHECK(missRep.exitCode == ExitCode::MissingManifest && missRep.errorCode == ErrorCode::NotFound &&
                   !missRep.manifestLoaded && missRep.activeAllocations == 0u && missRep.activeBytes == 0u);

        // Empty manifest file rejected deterministically.
        NOVA_CHECK(host.WriteUser("user://empty.json", {}).IsOk());
        RunConfig emptyCfg{};
        emptyCfg.ticks = 4u;
        emptyCfg.hasManifestPath = true;
        memcpy(emptyCfg.manifestPath, "user://empty.json", 18u);
        const RunReport emptyRep = ExecuteConfiguredRun(emptyCfg, &host);
        NOVA_CHECK(emptyRep.exitCode == ExitCode::InvalidConfig && !emptyRep.manifestLoaded &&
                   emptyRep.activeAllocations == 0u && emptyRep.activeBytes == 0u);

        // Valid manifest file runs deterministically across repeated executions.
        const uint8_t manifestData[] = {'{', '"', 'v', '"', ':', '1', '}'};
        NOVA_CHECK(host.WriteUser("user://manifest.json", {manifestData, sizeof(manifestData)}).IsOk());
        RunConfig okCfg{};
        okCfg.ticks = 6u;
        okCfg.fixedDeltaSeconds = 0.01;
        okCfg.hasManifestPath = true;
        memcpy(okCfg.manifestPath, "user://manifest.json", 21u);
        const RunReport r1 = ExecuteConfiguredRun(okCfg, &host);
        const RunReport r2 = ExecuteConfiguredRun(okCfg, &host);
        NOVA_CHECK(r1.exitCode == ExitCode::Ok && r1.errorCode == ErrorCode::Ok && r1.manifestLoaded &&
                   r1.executedTicks == 6u && r1.committedTicks == 6u && r1.activeAllocations == 0u &&
                   r1.activeBytes == 0u);
        NOVA_CHECK(r2.exitCode == ExitCode::Ok && r2.finalState == r1.finalState && r2.executedTicks == 6u);

        // Startup cancellation returns ExitCode::Canceled with 0 leaks.
        RunConfig cancelCfg = okCfg;
        cancelCfg.cancelStartup = true;
        const RunReport cancelRep = ExecuteConfiguredRun(cancelCfg, &host);
        NOVA_CHECK(cancelRep.exitCode == ExitCode::Canceled && cancelRep.errorCode == ErrorCode::Canceled &&
                   cancelRep.executedTicks == 0u && cancelRep.activeAllocations == 0u && cancelRep.activeBytes == 0u);
    }

    // 6) Bounded report formatting (capacity 0, 1, tiny, exact, control-char sanitization).
    {
        RunReport rep{};
        rep.exitCode = ExitCode::InvalidConfig;
        rep.executedTicks = 0u;
        rep.committedTicks = 0u;
        rep.finalState = 42u;
        rep.manifestLoaded = false;
        memcpy(rep.diagnostic, "bad\nline\r\tmsg", 14u);

        char full[512]{};
        const size_t fullLen = FormatRunReport(rep, full, sizeof(full));
        NOVA_CHECK(fullLen > 40u && fullLen < sizeof(full) && strlen(full) == fullLen);
        NOVA_CHECK(strstr(full, "HeadlessRun exit=3 status=invalid_config ") != nullptr);
        NOVA_CHECK(strstr(full, "diag=bad_line__msg") != nullptr);
        NOVA_CHECK(strchr(full, '\n') == nullptr && strchr(full, '\r') == nullptr);

        char sentinel = 'Q';
        NOVA_CHECK(FormatRunReport(rep, nullptr, 0u) == fullLen);
        NOVA_CHECK(FormatRunReport(rep, &sentinel, 0u) == fullLen && sentinel == 'Q');
        char one[1]{'X'};
        NOVA_CHECK(FormatRunReport(rep, one, 1u) == fullLen && one[0] == '\0');
        char tiny[16]{};
        NOVA_CHECK(FormatRunReport(rep, tiny, sizeof(tiny)) == fullLen && strlen(tiny) == 15u);
    }

    NOVA_CHECK(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u);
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
        !run("KERN-07", EventCounterLifecycle()) || !run("HEAD-01/02", Shell()) || !run("stage order", StageOrder()) ||
        !run("WP02 four clock domains", FourClockDomains()) ||
        !run("WP02 fixed-step fail-stop & determinism", FixedStepFailStopAndDeterminism()) ||
        !run("WP02 capacity & ParallelForRange", KernelCapacityAndParallelForRange()) ||
        !run("R6 headless CLI/config/report hardening", HeadlessCliConfigAndReportHardening())) {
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
