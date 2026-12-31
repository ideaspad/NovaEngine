#include "project/io.hpp"

#include <nova/services.hpp>

#include <stdio.h>
#include <stdlib.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace {
using namespace nova;
using namespace nova::resources;

const char* currentCase = "args";

[[noreturn]] void Fail(int line, const char* check) noexcept {
    fprintf(stderr, "requests %s line %d failed %s\n", currentCase, line, check);
    exit(1);
}

#define REQUIRE(test)                                                                                                  \
    do {                                                                                                               \
        if (!(test)) {                                                                                                 \
            Fail(__LINE__, #test);                                                                                     \
        }                                                                                                              \
    } while (false)

void Expect(Result result, int line, Status status = Status::Ok, Fault fault = Fault::None) noexcept {
    if (result.status != status || result.fault != fault) {
        fprintf(stderr, "actual %u/%u expected %u/%u file=%u offset=%llu shortage=%llu\n",
                static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
                static_cast<unsigned>(status), static_cast<unsigned>(fault), static_cast<unsigned>(result.file),
                static_cast<unsigned long long>(result.offset), static_cast<unsigned long long>(result.shortage));
        Fail(line, "result");
    }
}
#define OK(call) Expect((call), __LINE__)
#define REJECT(call, code, reason) Expect((call), __LINE__, Status::code, Fault::reason)

constexpr Key kFirst{0xd800000000000001ull, 0, 0, Kind::Texture};
constexpr Key kSlice{kFirst.guid, 7, 1, Kind::Texture};
constexpr Key kSecond{0xd800000000000002ull, 0, 0, Kind::Texture};
constexpr Key kHeader{0xc300000000000012ull, 0, 0, Kind::Texture};
constexpr uint32_t kBlockBytes = 80;

struct App {
    sample::Files files{};
    modules::ServiceSet services{};
    ServiceConfig config{};
    RuntimeToken runtime{};
    MountInfo info{};
    uint32_t games = 0;
    uint32_t accepted = 0;
    uint32_t delivered = 0;
    uint32_t settled = 0;
#if defined(_WIN32)
    DWORD owner = GetCurrentThreadId();
#endif

    void Open(const char* const* args, Limits limits = {}) noexcept {
        MountInput input{};
        REQUIRE(sample::Parse(args, files, input));
        config.supports = sample::Supports;
        config.limits = limits;
        const modules::Service descriptor{1, nullptr, 0, &config, ResourceService};
        modules::ServicePath path{};
        REQUIRE(services.Create(&descriptor, 1, path, runtime) == Status::Ok);
        REQUIRE(Start(runtime) == Status::Ok && services.Query(runtime, 1) == Status::Ok);
        OK(Mount(Data(), input, info));
        REQUIRE(info.version.runtime == runtime && info.onDemand == 65 && info.startup == 2);
        REQUIRE(files.refs == 1 && files.Count(File::OnDemand).sizes == 0 && files.Count(File::OnDemand).reads == 0);
        REQUIRE(State().active == 184);
    }

    Store& Data() const noexcept {
        REQUIRE(config.store);
        return *config.store;
    }

    void CheckOwner() const noexcept {
#if defined(_WIN32)
        REQUIRE(GetCurrentThreadId() == owner);
#endif
    }

    Stats State() const noexcept {
        Stats stats{};
        OK(Inspect(Data(), stats));
        return stats;
    }

    Ticket Take() const noexcept {
        Ticket job{};
        OK(TakeWork(Data(), job));
        REQUIRE(job.runtime == runtime && job.mount == info.version.mount && job.serial);
        return job;
    }

    void Empty() const noexcept {
        Ticket job{};
        REJECT(TakeWork(Data(), job), Pending, None);
    }

    void PumpJobs(uint32_t count, uint32_t limit = 1) const noexcept {
        uint32_t processed = UINT32_MAX;
        OK(PumpReads(Data(), limit, processed));
        REQUIRE(processed == count);
    }

    Ticket Complete() const noexcept {
        const Ticket job = Take();
        OK(RunWork(Data(), job));
        PumpJobs(1);
        return job;
    }

    static Status Game(void* context, const FrameView& view) noexcept {
        App& app = *static_cast<App*>(context);
        app.CheckOwner();
        REQUIRE(view.token.runtime == app.runtime && view.token.frameId == app.games + 1);
        ++app.games;
        return Status::Ok;
    }

    void Tick() noexcept {
        FrameReport report{};
        REQUIRE(RunHeadlessFrame(runtime, {100u + games}, {this, Game}, report) == Status::Ok);
        REQUIRE(report.entered && report.closed && report.token.frameId == games);
    }

    void Finish() noexcept {
        REQUIRE(RequestStop(runtime) == Status::Ok);
        REQUIRE(Pump(runtime) == Status::Ok);
        REQUIRE(!config.store && files.refs == 0 && files.retains == files.releases);
        REQUIRE(accepted == settled);
        REQUIRE(Release(runtime) == Status::Ok);
    }
};

struct Receiver {
    App* app = nullptr;
    Key key{};
    RequestToken token{};
    uint64_t identity = 17;
    uint64_t subscribed = 1;
    uint64_t generation = 1;
    uint32_t checks = 0;
    uint32_t order = 0;
    uint32_t gamesBefore = 0;
    uint32_t settlements = 0;
    Status outcome = Status::Pending;
    Result received{};
    Lease lease{};
    Receiver* peer = nullptr;
    Receiver* next = nullptr;
    bool probe = false;
    bool keep = false;
    bool stopOnCheck = false;
    Status response = Status::Ok;

    Listener Sink() noexcept {
        return {this, identity, subscribed, Alive, Deliver, Settle};
    }

    void Subscribe(App& host, Key desired = kFirst) noexcept {
        app = &host;
        key = desired;
        subscribed = generation;
        OK(Request(host.Data(), key, Sink(), token));
        REQUIRE(token.runtime == host.runtime && token.serial && !checks && !order && !settlements);
        ++host.accepted;
    }

    void CancelNow() const noexcept {
        OK(Cancel(app->Data(), token));
        REQUIRE(settlements == 1 && !order && outcome == Status::Cancelled);
    }

    void Success(uint32_t prior = 0) const noexcept {
        REQUIRE(checks == 1 && order && settlements == 1 && gamesBefore == prior);
        REQUIRE(outcome == Status::Ok);
        OK(received);
    }

    void Reentry() noexcept {
        RequestToken extra{};
        REQUIRE(Request(app->Data(), key, Sink(), extra).status == Status::Reentrant);
        REQUIRE(Cancel(app->Data(), token).status == Status::Reentrant);
    }

    static bool Alive(void* context, uint64_t owner, uint64_t version) noexcept {
        Receiver& self = *static_cast<Receiver*>(context);
        self.app->CheckOwner();
        REQUIRE(owner == self.identity && version == self.subscribed && !self.checks && !self.settlements);
        ++self.checks;
        if (self.probe) {
            self.Reentry();
        }
        if (self.stopOnCheck) {
            REQUIRE(RequestStop(self.app->runtime) == Status::Ok);
        }
        return self.generation == version;
    }

    static Status Deliver(void* context, RequestToken request, const Notice& notice) noexcept {
        Receiver& self = *static_cast<Receiver*>(context);
        App& app = *self.app;
        app.CheckOwner();
        REQUIRE(request == self.token && notice.version == app.info.version && notice.key == self.key);
        REQUIRE(notice.owner == self.identity && notice.generation == self.generation);
        REQUIRE(self.checks == 1 && !self.order && !self.settlements);
        self.order = ++app.delivered;
        self.gamesBefore = app.games;
        self.received = notice.result;
        if (self.keep) {
            OK(Acquire(app.Data(), self.key, notice.version, self.lease));
            View view{};
            OK(Read(app.Data(), self.lease, view));
            REQUIRE(view.data && view.bytes == kBlockBytes && view.pixels && view.width == 2 && view.height == 2);
        }
        if (self.peer) {
            REJECT(Cancel(app.Data(), self.token), Stale, Expired);
            self.peer->CancelNow();
            REQUIRE(!self.settlements);
            self.next->Subscribe(app, self.key);
        }
        return self.response;
    }

    static void Settle(void* context, RequestToken request, Status status) noexcept {
        Receiver& self = *static_cast<Receiver*>(context);
        self.app->CheckOwner();
        REQUIRE(self.token == request && !self.settlements);
        ++self.settlements;
        ++self.app->settled;
        self.outcome = status;
        if (self.probe) {
            self.Reentry();
        }
    }
};

struct Ordinary {
    RequestToken token{};
    uint32_t deliveries = 0;
    uint32_t settlements = 0;
    bool stop = false;
    Receiver* expire = nullptr;

    static Status Deliver(void* context, RequestToken request, uint64_t value) noexcept {
        Ordinary& self = *static_cast<Ordinary*>(context);
        REQUIRE(self.token == request && value == 77 && !self.deliveries);
        ++self.deliveries;
        if (self.expire) {
            ++self.expire->generation;
        }
        return self.stop ? RequestStop(request.runtime) : Status::Ok;
    }

    static void Settle(void* context, RequestToken request, Status status) noexcept {
        Ordinary& self = *static_cast<Ordinary*>(context);
        REQUIRE(self.token == request && !self.settlements);
        REQUIRE(status == (self.deliveries ? Status::Ok : Status::Cancelled));
        ++self.settlements;
    }

    void Begin(const App& app) noexcept {
        REQUIRE(BeginRequest(app.runtime, {this, Deliver, Settle}, token) == Status::Ok);
    }
};

using Args = const char* const*;

void FullInbox(Args args) noexcept {
    App app{};
    app.Open(args);
    Ordinary foreign[kRequestCapacity]{};
    for (Ordinary& item : foreign) {
        item.Begin(app);
    }
    Receiver first{};
    REJECT(Request(app.Data(), kFirst, first.Sink(), first.token), Capacity, ReceiptLimit);
    REQUIRE(!first.token.serial && !app.State().receipts && !app.State().work && !app.State().reserved);
    app.Empty();
    REQUIRE(!app.files.Count(File::OnDemand).sizes);
    REQUIRE(CancelRequest(foreign[0].token) == Status::Ok);
    first.Subscribe(app);
    REQUIRE(first.token.serial == kRequestCapacity + 1);
    const RequestToken saved = first.token;
    REJECT(Request(app.Data(), kSecond, first.Sink(), first.token), Conflict, Argument);
    REQUIRE(first.token == saved);
    const Ticket ticket = app.Take();
    Ticket copy = ticket;
    REJECT(TakeWork(app.Data(), copy), Conflict, Argument);
    REQUIRE(copy == ticket);
    OK(RunWork(app.Data(), ticket));
    app.PumpJobs(1);
    app.Tick();
    first.Success();
    for (uint32_t i = 1; i < kRequestCapacity; ++i) {
        REQUIRE(!foreign[i].deliveries && !foreign[i].settlements);
    }
    app.Finish();
    for (const Ordinary& item : foreign) {
        REQUIRE(item.settlements == 1);
    }
}

void DistinctLimits(Args args) noexcept {
    for (uint32_t count = 1; count <= 3; count += 2) {
        App app{};
        Limits limits{};
        limits.work = 1;
        limits.receipts = count;
        app.Open(args, limits);
        Receiver whole{}, sub{}, other{};
        whole.Subscribe(app);
        if (count == 1) {
            REJECT(Request(app.Data(), kSlice, sub.Sink(), sub.token), Capacity, ReceiptLimit);
        } else {
            sub.Subscribe(app, kSlice);
            REJECT(Request(app.Data(), kSecond, other.Sink(), other.token), Capacity, WorkLimit);
            sub.CancelNow();
        }
        const Stats state = app.State();
        REQUIRE(state.work == 1 && state.receipts == 1 && state.scratch == kBlockBytes &&
                state.reserved == kBlockBytes);
        whole.CancelNow();
        app.Empty();
        REQUIRE(!app.State().work && !app.State().reserved && !app.State().scratch && !app.files.cancels);
        other.Subscribe(app, kSecond);
        app.Complete();
        app.Tick();
        other.Success();
        app.Finish();
    }
}

void PinStartup(App& app) noexcept {
    OK(Prioritize(app.Data(), kHeader, Priority::Fixed));
    const Key main{0xc300000000000021ull, 0, 0, Kind::Prefab};
    OK(Prioritize(app.Data(), main, Priority::Fixed));
    REQUIRE(app.State().fixed == 184);
}

void ByteLimits(Args args) noexcept {
    for (uint32_t mode = 0; mode < 3; ++mode) {
        App app{};
        Limits limits{};
        limits.payloadBytes = mode == 0 ? 263 : 264;
        limits.scratchBytes = mode == 1 ? 79 : 80;
        limits.fixedBytes = 184;
        app.Open(args, limits);
        PinStartup(app);
        Receiver target{};
        if (mode != 2) {
            const Result failure = Request(app.Data(), kFirst, target.Sink(), target.token);
            Expect(failure, __LINE__, Status::Capacity, mode == 0 ? Fault::PayloadBudget : Fault::ScratchBudget);
            REQUIRE(failure.shortage == 1 && !target.token.serial && !app.files.Count(File::OnDemand).sizes);
            REQUIRE(!app.State().work && !app.State().receipts && !app.State().reserved && !app.State().scratch);
        } else {
            target.Subscribe(app);
            app.Complete();
            app.Tick();
            target.Success();
            REQUIRE(app.State().active == 264 && !app.State().reserved && !app.State().scratch);
        }
        app.Finish();
    }
}

void SharedBlock(Args args) noexcept {
    App app{};
    app.Open(args);
    Receiver whole{}, sub{}, again{}, bad{};
    whole.Subscribe(app);
    sub.Subscribe(app, kSlice);
    again.Subscribe(app, kSlice);
    Key wrong = kFirst;
    wrong.type = Kind::Prefab;
    REJECT(Request(app.Data(), wrong, bad.Sink(), bad.token), Invalid, Type);
    wrong = kFirst;
    wrong.variant = 2;
    REJECT(Request(app.Data(), wrong, bad.Sink(), bad.token), Invalid, Variant);
    wrong = kSlice;
    wrong.localId = 0;
    REJECT(Request(app.Data(), wrong, bad.Sink(), bad.token), Invalid, LocalId);
    wrong.localId = 8;
    REJECT(Request(app.Data(), wrong, bad.Sink(), bad.token), Invalid, LocalId);
    REQUIRE(!bad.token.serial && app.State().receipts == 3 && app.State().reserved == kBlockBytes);
    whole.keep = true;
    sub.keep = true;
    app.Complete();
    app.Empty();
    app.Tick();
    whole.Success();
    sub.Success();
    again.Success();
    View image{}, region{};
    OK(Read(app.Data(), whole.lease, image));
    OK(Read(app.Data(), sub.lease, region));
    REQUIRE(image.data == region.data && region.sliceWidth == 1 && region.sliceHeight == 1);
    REQUIRE(app.State().readers == 2 && app.State().readsStarted == 1 && app.State().readsFinished == 1);
    OK(Release(app.Data(), whole.lease));
    OK(Release(app.Data(), sub.lease));
    app.Finish();
}

void Scope(Args args) noexcept {
    App a{}, b{};
    a.Open(args);
    b.Open(args + 6);
    REQUIRE(a.info.version.revision != b.info.version.revision);
    Receiver first{}, second{};
    first.Subscribe(a);
    second.Subscribe(b);
    Ordinary other{};
    other.Begin(a);
    REQUIRE(first.token.serial == second.token.serial);
    REJECT(Cancel(a.Data(), second.token), Stale, Expired);
    REJECT(Cancel(a.Data(), other.token), Stale, Expired);
    RequestToken stale = first.token;
    ++stale.runtime.generation;
    REJECT(Cancel(a.Data(), stale), Stale, Expired);
    REQUIRE(!a.settled && !b.settled && !other.settlements);
    REQUIRE(PostCompletion(other.token, 77) == Status::Ok);
    a.Complete();
    b.Complete();
    b.Tick();
    a.Tick();
    first.Success();
    second.Success();
    REQUIRE(other.deliveries == 1 && other.settlements == 1);
    REJECT(Cancel(a.Data(), first.token), Stale, Expired);
    a.Finish();
    b.Finish();
}

// On Windows each lane enters the actual file callback before the owner
// continues. On Web the same issued tickets are run serially at Join.
struct Lane {
    Store* store = nullptr;
    Ticket job{};
#if defined(_WIN32)
    HANDLE ready = nullptr;
    HANDLE proceed = nullptr;
    HANDLE worker = nullptr;
    DWORD workerId = 0;

    static DWORD WINAPI Work(void* opaque) noexcept {
        Lane& lane = *static_cast<Lane*>(opaque);
        lane.workerId = GetCurrentThreadId();
        OK(RunWork(*lane.store, lane.job));
        return 0;
    }
#endif

    void Begin(App& app, Ticket ticket) noexcept {
        store = &app.Data();
        job = ticket;
#if defined(_WIN32)
        ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        proceed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        REQUIRE(ready && proceed);
        worker = CreateThread(nullptr, 0, Work, this, 0, nullptr);
        REQUIRE(worker && WaitForSingleObject(ready, 30000) == WAIT_OBJECT_0);
        REQUIRE(workerId != app.owner);
#endif
    }

    void Join() noexcept {
#if defined(_WIN32)
        REQUIRE(SetEvent(proceed) && WaitForSingleObject(worker, 30000) == WAIT_OBJECT_0);
        REQUIRE(CloseHandle(worker) && CloseHandle(ready) && CloseHandle(proceed));
#else
        OK(RunWork(*store, job));
#endif
    }
};

struct Gates {
    Lane lanes[2]{};

    explicit Gates(App& app) noexcept {
#if defined(_WIN32)
        app.files.hookContext = this;
        app.files.beforeRead = BeforeRead;
#else
        (void)app;
#endif
    }

#if defined(_WIN32)
    static void BeforeRead(void* context, File file, uint64_t job, uint64_t, uint32_t) noexcept {
        if (file != File::OnDemand) {
            return;
        }
        for (Lane& lane : static_cast<Gates*>(context)->lanes) {
            if (lane.job.serial == job) {
                REQUIRE(lane.workerId == GetCurrentThreadId());
                REQUIRE(SetEvent(lane.ready));
                REQUIRE(WaitForSingleObject(lane.proceed, 30000) == WAIT_OBJECT_0);
                return;
            }
        }
    }
#endif
};

#if defined(_WIN32)
struct Denied {
    Store* store;
    Listener listener;
    RequestToken existing;
    static DWORD WINAPI Verify(void* opaque) noexcept {
        Denied& test = *static_cast<Denied*>(opaque);
        Ticket ticket{};
        Stats stats{};
        RequestToken token{};
        uint32_t processed = 0;
        REJECT(TakeWork(*test.store, ticket), WrongThread, Argument);
        REJECT(Inspect(*test.store, stats), WrongThread, Argument);
        REJECT(PumpReads(*test.store, 1, processed), WrongThread, Argument);
        REJECT(Request(*test.store, kSecond, test.listener, token), WrongThread, Argument);
        REJECT(Cancel(*test.store, test.existing), WrongThread, Argument);
        REQUIRE(!ticket.serial && !token.serial);
        return 0;
    }
};
#endif

void WrongTicket(Args args) noexcept {
    App a{}, b{};
    a.Open(args);
    b.Open(args + 6);
    Receiver target{};
    target.Subscribe(a);
#if defined(_WIN32)
    Denied denied{&a.Data(), target.Sink(), target.token};
    HANDLE worker = CreateThread(nullptr, 0, Denied::Verify, &denied, 0, nullptr);
    REQUIRE(worker && WaitForSingleObject(worker, 30000) == WAIT_OBJECT_0);
    REQUIRE(CloseHandle(worker));
#endif
    const Ticket ticket = a.Take();
    REJECT(RunWork(b.Data(), ticket), Stale, Expired);
    Ticket wrong = ticket;
    ++wrong.runtime.generation;
    REJECT(RunWork(a.Data(), wrong), Stale, Expired);
    wrong = ticket;
    ++wrong.mount;
    REJECT(RunWork(a.Data(), wrong), Stale, Expired);
    wrong = ticket;
    ++wrong.serial;
    REJECT(RunWork(a.Data(), wrong), Stale, Expired);
    REQUIRE(!a.files.Count(File::OnDemand).reads && !b.files.Count(File::OnDemand).reads);
    REQUIRE(a.State().work == 1 && a.State().receipts == 1 && !b.State().work);
    OK(RunWork(a.Data(), ticket));
    a.PumpJobs(1);
    a.Tick();
    target.Success();
    a.Finish();
    b.Finish();
}

void Duplicate(Args args) noexcept {
    App app{};
    app.Open(args);
    Receiver target{};
    target.Subscribe(app);
    const Ticket ticket = app.Take();
    Gates gates(app);
    Lane& lane = gates.lanes[0];
    lane.Begin(app, ticket);
#if defined(_WIN32)
    REJECT(RunWork(app.Data(), ticket), Stale, Expired);
#endif
    lane.Join();
    REJECT(RunWork(app.Data(), ticket), Stale, Expired);
    app.PumpJobs(1);
    REJECT(RunWork(app.Data(), ticket), Stale, Expired);
    app.PumpJobs(0);
    REQUIRE(app.State().readsStarted == 1 && app.State().readsFinished == 1);
    app.Tick();
    target.Success();
    app.Finish();
}

// A third job reuses the first slot. A one-item pump still owes the
// already completed second job its turn before revisiting that slot.
void RoundRobin(Args args) noexcept {
    App app{};
    Limits limits{};
    limits.work = 2;
    app.Open(args, limits);
    Receiver first{}, second{}, third{};
    first.Subscribe(app);
    second.Subscribe(app, kSecond);
    OK(RunWork(app.Data(), app.Take()));
    OK(RunWork(app.Data(), app.Take()));
    app.PumpJobs(1);
    third.Subscribe(app, Key{kFirst.guid + 2, 0, 0, Kind::Texture});
    OK(RunWork(app.Data(), app.Take()));
    app.PumpJobs(1);
    app.Tick();
    first.Success();
    second.Success();
    REQUIRE(!third.checks && !third.settlements);
    app.PumpJobs(1);
    app.Tick();
    third.Success(1);
    app.Finish();
}

void ColdTickets(Args args) noexcept {
    App app{};
    app.Open(args);
    constexpr uint32_t count = 8;
    Receiver sinks[count]{};
    Ticket tickets[count]{};
    for (uint32_t i = 0; i < count; ++i) {
        sinks[i].Subscribe(app, Key{kFirst.guid + i, 0, 0, Kind::Texture});
        tickets[i] = app.Take();
    }
    const uint64_t baseline = app.State().readBytes;
    for (uint32_t i = count; i; --i) {
        OK(RunWork(app.Data(), tickets[i - 1]));
    }
    const uint64_t bytes = app.files.Count(File::OnDemand).bytes;
    printf("cold tickets=%u bytes=%llu\n", count, static_cast<unsigned long long>(bytes));
    REQUIRE(bytes == 5304 + (count - 1) * kBlockBytes);
    app.PumpJobs(count, count);
    REQUIRE(app.State().readBytes == baseline + bytes && !app.State().reserved);
    app.Tick();
    for (const Receiver& sink : sinks) {
        sink.Success();
    }
    app.Finish();
}

#if defined(_WIN32)
void ColdWorkers(Args args) noexcept {
    enum class Mode { Success, CancelScan, Corrupt, CancelBoth, CorruptFirst };
    constexpr Mode modes[]{Mode::Success, Mode::CancelScan, Mode::Corrupt, Mode::CancelBoth, Mode::CorruptFirst};
    for (Mode mode : modes) {
        App app{};
        app.Open(args);
        Receiver first{}, second{}, retry{};
        first.Subscribe(app);
        second.Subscribe(app, kSecond);
        Gates gates(app);
        gates.lanes[0].Begin(app, app.Take());
        gates.lanes[1].Begin(app, app.Take());
        if (mode == Mode::CancelScan || mode == Mode::CancelBoth) {
            first.CancelNow();
            REQUIRE(!app.files.cancels);
        }
        if (mode == Mode::CancelBoth) {
            second.CancelNow();
            REQUIRE(app.files.cancels == 2);
        }
        if (mode != Mode::CorruptFirst) {
            gates.lanes[1].Join();
            // The range read has returned but the package digest is still outstanding.
            if (mode != Mode::CancelBoth) {
                app.PumpJobs(0, 2);
                REQUIRE(app.State().active == 184 && app.State().reserved == 2 * kBlockBytes);
            }
        }
        const bool corrupt = mode == Mode::Corrupt || mode == Mode::CorruptFirst;
        if (corrupt) {
            app.files.at = 5303;
            app.files.corrupt = File::OnDemand;
        }
        gates.lanes[0].Join();
        if (mode == Mode::CorruptFirst) {
            app.PumpJobs(1);
            gates.lanes[1].Join();
            app.PumpJobs(1);
        } else {
            app.PumpJobs(2, 2);
        }
        REQUIRE(!app.State().reserved && !app.State().scratch);
        REQUIRE(app.files.Count(File::OnDemand).bytes == 5304 + kBlockBytes);
        app.Tick();
        if (corrupt) {
            REQUIRE(first.received.fault == Fault::Digest && second.received.fault == Fault::Digest);
            REQUIRE(app.State().active == 184);
            app.files.corrupt = File::None;
            retry.Subscribe(app, kSecond);
            app.Complete();
            app.Tick();
            retry.Success(1);
            REQUIRE(app.files.Count(File::OnDemand).bytes == 2 * 5304 + kBlockBytes);
        } else if (mode == Mode::CancelBoth) {
            REQUIRE(app.State().late == 2 && app.State().active == 184);
        } else {
            if (mode == Mode::Success) {
                first.Success();
            }
            second.Success();
        }
        app.Finish();
    }
}
#endif

void Overlap(Args args) noexcept {
    ColdTickets(args);
#if defined(_WIN32)
    ColdWorkers(args);
#endif
    RoundRobin(args);
    App app{};
    app.Open(args);
    Receiver warm{}, first{}, second{};
    warm.Subscribe(app, kSecond);
    app.Complete();
    app.Tick();
    warm.Success();
    first.Subscribe(app, kFirst);
    const Key third{kFirst.guid + 2, 0, 0, Kind::Texture};
    second.Subscribe(app, third);
    Gates gates(app);
    gates.lanes[0].Begin(app, app.Take());
    gates.lanes[1].Begin(app, app.Take());
#if defined(_WIN32)
    REQUIRE(gates.lanes[0].workerId != gates.lanes[1].workerId);
#endif
    REQUIRE(app.State().work == 2 && app.State().reserved == 2 * kBlockBytes);
    app.PumpJobs(0, 2);
    gates.lanes[1].Join();
    app.PumpJobs(1);
    REQUIRE(app.State().work == 1 && !second.order);
    gates.lanes[0].Join();
    app.PumpJobs(1);
    REQUIRE(!app.State().work && !app.State().scratch && !first.order);
    app.Tick();
    first.Success(1);
    second.Success(1);
    REQUIRE(second.order < first.order);
    app.Finish();
}

void CancelStages(Args args) noexcept {
    {
        App app{};
        app.Open(args);
        Receiver whole{}, sub{};
        whole.Subscribe(app);
        sub.identity = 18;
        sub.Subscribe(app, kSlice);
        Gates gates(app);
        gates.lanes[0].Begin(app, app.Take());
        sub.CancelNow();
        REQUIRE(!app.files.cancels && app.State().receipts == 1 && app.State().work == 1);
        gates.lanes[0].Join();
        app.PumpJobs(1);
        app.Tick();
        whole.Success();
        REQUIRE(!app.files.cancels && !app.State().late && app.State().cancels == 1);
        app.Finish();
    }
    for (unsigned phase = 0; phase < 5; ++phase) {
        App app{};
        app.Open(args);
        Receiver target{}, retry{};
        target.Subscribe(app);
        Gates gates(app);
        Ticket old{};
        if (phase != 0) {
            old = app.Take();
        }
        if (phase == 2) {
            gates.lanes[0].Begin(app, old);
        } else if (phase >= 3) {
            OK(RunWork(app.Data(), old));
            if (phase == 4) {
                app.PumpJobs(1);
            }
        }
        target.CancelNow();
        REJECT(Cancel(app.Data(), target.token), Stale, Expired);
        REQUIRE(app.State().cancels == 1 && !app.State().receipts);
        if (phase > 0 && phase < 4) {
            REQUIRE(app.State().work == 1 && app.State().reserved == kBlockBytes);
            if (phase == 1) {
                OK(RunWork(app.Data(), old));
                REQUIRE(!app.files.Count(File::OnDemand).sizes);
            } else if (phase == 2) {
                gates.lanes[0].Join();
            }
            app.PumpJobs(1);
            REQUIRE(app.State().late == 1);
        } else {
            app.Empty();
            REQUIRE(!app.State().late);
        }
#if defined(_WIN32)
        REQUIRE(app.files.cancels == (phase == 2 ? 1u : 0u));
        if (phase == 2) {
            REQUIRE(app.files.cancelledJob == old.serial);
        }
#else
        REQUIRE(!app.files.cancels);
#endif
        REQUIRE(!app.State().work && !app.State().reserved && !app.State().scratch);
        retry.Subscribe(app);
        if (phase != 4) {
            REQUIRE(app.Complete() != old);
        } else {
            app.Empty();
        }
        app.Tick();
        retry.Success();
        REQUIRE(!target.order && target.settlements == 1);
        app.Finish();
    }
}

void Late(Args args) noexcept {
    for (uint32_t slots = 1; slots <= 2; ++slots) {
        App app{};
        Limits limits{};
        limits.work = slots;
        app.Open(args, limits);
        Receiver old{}, retry{};
        old.Subscribe(app);
        const Ticket stale = app.Take();
        Gates gates(app);
        gates.lanes[0].Begin(app, stale);
        old.CancelNow();
        REQUIRE(app.State().reserved == kBlockBytes && app.State().work == 1);
        if (slots == 1) {
            REJECT(Request(app.Data(), kFirst, retry.Sink(), retry.token), Capacity, WorkLimit);
        } else {
            retry.keep = true;
            retry.Subscribe(app);
            REQUIRE(app.State().reserved == 2 * kBlockBytes);
            REQUIRE(app.Complete() != stale);
            app.Tick();
            retry.Success();
            REQUIRE(app.State().readers == 1);
        }
        app.files.failRead = File::OnDemand;
        gates.lanes[0].Join();
        app.files.failRead = File::None;
        app.PumpJobs(1);
        REQUIRE(app.State().late == 1 && !app.State().reserved && !app.State().scratch);
        if (slots == 1) {
            retry.Subscribe(app);
            REQUIRE(app.Complete() != stale);
            app.Tick();
            retry.Success();
        } else {
            View view{};
            OK(Read(app.Data(), retry.lease, view));
            REQUIRE(view.bytes == kBlockBytes && view.pixels && app.State().active == 264);
            OK(Release(app.Data(), retry.lease));
        }
        REQUIRE(old.settlements == 1 && !old.order && retry.settlements == 1);
        app.Finish();
    }
}

struct NestedWork {
    Store* store;
    Ticket next;
    bool attempted = false;

    static void ReadAgain(void* context, File, uint64_t, uint64_t, uint32_t) noexcept {
        NestedWork& action = *static_cast<NestedWork*>(context);
        if (!action.attempted) {
            action.attempted = true;
            REJECT(RunWork(*action.store, action.next), Reentrant, Argument);
        }
    }
};

void Fallback(Args args) noexcept {
    {
        App app{};
        app.Open(args);
        Receiver first{}, next{};
        first.Subscribe(app);
        next.Subscribe(app, kSecond);
        const Ticket job = app.Take();
        NestedWork action{&app.Data(), app.Take()};
        app.files.hookContext = &action;
        app.files.beforeRead = NestedWork::ReadAgain;
        OK(RunWork(app.Data(), job));
        REQUIRE(action.attempted);
        OK(RunWork(app.Data(), action.next));
        app.PumpJobs(2, 2);
        app.Tick();
        first.Success();
        next.Success();
        app.Finish();
    }
    for (unsigned phase = 0; phase < 3; ++phase) {
        App app{};
        app.Open(args);
        Receiver target{};
        target.Subscribe(app);
        const Ticket job = app.Take();
        if (phase == 1) {
            target.CancelNow();
        } else if (phase == 2) {
            REQUIRE(RequestStop(app.runtime) == Status::Ok && Pump(app.runtime) == Status::Pending);
            REQUIRE(target.outcome == Status::Cancelled);
        }
        OK(RunWork(app.Data(), job));
        if (phase != 2) {
            app.PumpJobs(1);
        }
        if (!phase) {
            app.Tick();
            target.Success();
        } else {
            REQUIRE(!target.order && !app.files.Count(File::OnDemand).sizes);
        }
        app.Finish();
    }
}

void NoFrame(Args args) noexcept {
    App app{};
    app.Open(args);
    REQUIRE(nova::SetFocus(app.runtime, true) == Status::Ok);
    uint64_t serial = 0;
    REQUIRE(QueueInput(app.runtime, {1, InputKind::Press, 9, true}, serial) == Status::Ok);
    Receiver first{}, next{};
    first.Subscribe(app);
    next.Subscribe(app, kSecond);
    OK(RunWork(app.Data(), app.Take()));
    OK(RunWork(app.Data(), app.Take()));
    app.PumpJobs(0, 0);
    REQUIRE(app.State().work == 2 && app.State().readsFinished == 0);
    app.PumpJobs(1);
    REQUIRE(Pump(app.runtime) == Status::Ok);
    REQUIRE(app.State().work == 1 && app.State().readsFinished == 1);
    app.PumpJobs(1);
    for (unsigned i = 0; i < 9; ++i) {
        app.PumpJobs(0);
        REQUIRE(Pump(app.runtime) == Status::Ok);
    }
    FrameReport report{};
    REQUIRE(RunHeadlessFrame(app.runtime, {99, false}, {&app, App::Game}, report) == Status::Unavailable);
    REQUIRE(!report.closed && !report.entered && report.token == FrameToken{});
    InputReceipt receipt{};
    REQUIRE(TakeInputReceipt(app.runtime, receipt) == Status::Pending);
    REQUIRE(!app.games && !app.delivered && !app.settled && !first.checks && !next.checks);
    REQUIRE(app.State().receipts == 2 && app.State().active == 344);
    app.Tick();
    first.Success();
    next.Success();
    REQUIRE(first.order == 1 && next.order == 2);
    REQUIRE(TakeInputReceipt(app.runtime, receipt) == Status::Ok);
    REQUIRE(receipt.serial == serial && receipt.frame.frameId == 1 && receipt.result == InputResult::Ignored);
    REQUIRE(TakeInputReceipt(app.runtime, receipt) == Status::Pending);
    app.Finish();
}

void Expire(Args args) noexcept {
    App app{};
    app.Open(args);
    Ordinary trigger{};
    Receiver previous{}, later{}, live{}, retry{};
    trigger.Begin(app);
    trigger.expire = &later;
    REQUIRE(PostCompletion(trigger.token, 77) == Status::Ok);
    previous.Subscribe(app);
    later.identity = 18;
    later.Subscribe(app, kSlice);
    live.identity = 19;
    live.Subscribe(app);
    app.Complete();
    ++previous.generation;
    app.Tick();
    REQUIRE(trigger.deliveries == 1);
    const Receiver* stale[] = {&previous, &later};
    for (const Receiver* item : stale) {
        REQUIRE(item->checks == 1 && !item->order && item->outcome == Status::Stale && item->settlements == 1);
    }
    live.Success();
    retry.generation = previous.generation;
    retry.Subscribe(app);
    app.Empty();
    app.Tick();
    retry.Success(1);
    app.Finish();
}

void Cutoff(Args args) noexcept {
    App app{};
    app.Open(args);
    app.Tick();
    Receiver first{}, later{};
    first.Subscribe(app);
    app.Complete();
    later.Subscribe(app, kSecond);
    const Ticket ticket = app.Take();
    FrameReport report{};
    REQUIRE(RunHeadlessFrame(app.runtime, {99}, {&app, App::Game}, report) == Status::Invalid);
    REQUIRE(!report.closed && !report.token.frameId && !app.delivered && app.games == 1);
    FrameToken token{};
    REQUIRE(BeginFrame(app.runtime, {101}, token) == Status::Ok && token.frameId == 2);
    Gates gates(app);
    gates.lanes[0].Begin(app, ticket);
    gates.lanes[0].Join();
    REQUIRE(DispatchFrame(app.runtime, token, {&app, App::Game}) == Status::Ok);
    REQUIRE(EndFrame(app.runtime, token, report) == Status::Ok && report.closed);
    first.Success(1);
    REQUIRE(!later.order && !later.checks);
    app.PumpJobs(1);
    app.Tick();
    later.Success(2);
    app.Finish();
}

void Nested(Args args) noexcept {
    App app{};
    app.Open(args);
    Receiver rows[kRequestCapacity]{};
    Receiver nested{};
    rows[0].probe = true;
    rows[0].peer = &rows[1];
    rows[0].next = &nested;
    for (Receiver& row : rows) {
        row.Subscribe(app);
    }
    app.Complete();
    app.Tick();
    rows[0].Success();
    REQUIRE(rows[1].outcome == Status::Cancelled && rows[1].settlements == 1);
    for (uint32_t i = 2; i < kRequestCapacity; ++i) {
        rows[i].Success();
    }
    REQUIRE(nested.token.serial == kRequestCapacity + 1 && !nested.checks && !nested.settlements);
    REQUIRE(app.State().receipts == 1 && app.State().work == 0);
    app.Tick();
    nested.Success(1);
    app.Finish();
}

void StopDelivery(Args args) noexcept {
    for (unsigned mode = 0; mode < 4; ++mode) {
        App app{};
        app.Open(args);
        Receiver first{}, other{};
        Ordinary trigger{};
        if (mode == 3) {
            trigger.stop = true;
            trigger.Begin(app);
            REQUIRE(PostCompletion(trigger.token, 77) == Status::Ok);
        }
        first.stopOnCheck = mode == 2;
        first.Subscribe(app);
        other.Subscribe(app, kSlice);
        OK(RunWork(app.Data(), app.Take()));
        if (mode != 0) {
            app.PumpJobs(1);
        }
        if (mode < 2) {
            REQUIRE(RequestStop(app.runtime) == Status::Ok);
        }
        FrameReport report{};
        const Status result = RunHeadlessFrame(app.runtime, {1}, {&app, App::Game}, report);
        REQUIRE(result == (mode < 2 ? Status::Conflict : Status::Cancelled));
        REQUIRE(!report.entered && report.closed == (mode >= 2) && !app.games && !app.delivered);
        REQUIRE(first.checks == (mode == 2 ? 1u : 0u) && !other.checks);
        app.Finish();
        REQUIRE(first.outcome == Status::Cancelled && other.outcome == Status::Cancelled);
    }
}

void FailedDelivery(Args args) noexcept {
    const Status statuses[] = {Status::Failed, Status::Pending};
    for (Status response : statuses) {
        App app{};
        app.Open(args);
        Receiver first{}, other{};
        first.response = response;
        first.Subscribe(app);
        other.Subscribe(app);
        app.Complete();
        const Status error = response == Status::Pending ? Status::Invalid : Status::Failed;
        FrameReport report{};
        REQUIRE(RunHeadlessFrame(app.runtime, {1}, {&app, App::Game}, report) == error);
        REQUIRE(report.closed && !report.entered && report.firstError == error);
        REQUIRE(first.order == 1 && first.outcome == error && !app.games && !other.checks);
        RuntimeFailures failures{};
        REQUIRE(QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        REQUIRE(failures.first.point == FailurePoint::Delivery && failures.first.status == error);
        REQUIRE(failures.first.frameId == 1 && failures.first.request == first.token.serial);
        app.Finish();
        REQUIRE(other.outcome == Status::Cancelled && !other.order);
    }
}

void Hold(Args args) noexcept {
    App app{};
    app.Open(args);
    PinStartup(app);
    Receiver target{}, retry{};
    target.keep = true;
    target.Subscribe(app);
    app.Complete();
    Reclaimed report{};
    REJECT(Reclaim(app.Data(), kBlockBytes, report), Capacity, Held);
    REQUIRE(!report.bytes && report.heldGuid == kFirst.guid && report.pending == 1 && !report.readers);
    app.Tick();
    target.Success();
    REJECT(Reclaim(app.Data(), kBlockBytes, report), Capacity, Held);
    REQUIRE(!report.bytes && report.heldGuid == kFirst.guid && !report.pending && report.readers == 1);
    OK(Release(app.Data(), target.lease));
    OK(Reclaim(app.Data(), kBlockBytes, report));
    REQUIRE(report.bytes == kBlockBytes && app.State().active == 184);
    retry.Subscribe(app);
    app.Complete();
    app.Tick();
    retry.Success(1);
    REQUIRE(app.State().readsFinished == 2 && !app.State().receipts);
    app.Finish();
}

void Sources(Args args) noexcept {
    const Fault errors[] = {Fault::Missing, Fault::Truncated, Fault::Trailing, Fault::Digest, Fault::Source};
    for (Fault error : errors) {
        App app{};
        app.Open(args);
        if (error == Fault::Missing) {
            app.files.missing = File::OnDemand;
        } else if (error == Fault::Truncated) {
            app.files.shortRead = File::OnDemand;
        } else if (error == Fault::Trailing) {
            app.files.trailing = File::OnDemand;
        } else if (error == Fault::Digest) {
            // Damage an unselected block. The first read still owes a full pack digest.
            app.files.at = 167;
            app.files.corrupt = File::OnDemand;
        } else {
            app.files.failRead = File::OnDemand;
        }
        Receiver fail{}, retry{};
        fail.Subscribe(app);
        const Ticket first = app.Complete();
        app.Tick();
        REQUIRE(fail.order == 1 && fail.outcome == Status::Ok && fail.settlements == 1);
        REQUIRE(fail.received.status != Status::Ok && fail.received.fault == error &&
                fail.received.file == File::OnDemand);
        REQUIRE(app.State().active == 184 && !app.State().reserved && !app.State().scratch && !app.State().work);
        REQUIRE(!app.State().receipts);
        app.files.missing = File::None;
        app.files.shortRead = File::None;
        app.files.trailing = File::None;
        app.files.corrupt = File::None;
        app.files.failRead = File::None;
        app.files.at = UINT64_MAX;
        retry.Subscribe(app);
        REQUIRE(retry.token != fail.token && app.Complete() != first);
        app.Tick();
        retry.Success(1);
        REQUIRE(app.State().active == 264);
        RuntimeFailures failures{};
        REQUIRE(QueryFailures(app.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        REQUIRE(failures.first.point == FailurePoint::None);
        app.Finish();
    }
}

void Drain(Args args) noexcept {
    for (unsigned order = 0; order < 2; ++order) {
        App app{};
        app.Open(args);
        Lease reader{};
        OK(Acquire(app.Data(), kHeader, app.info.version, reader));
        Receiver target{}, denied{};
        target.Subscribe(app);
        Gates gates(app);
        gates.lanes[0].Begin(app, app.Take());
        REQUIRE(RequestStop(app.runtime) == Status::Ok && Pump(app.runtime) == Status::Pending);
        REQUIRE(target.outcome == Status::Cancelled && target.settlements == 1 && !target.order);
        REQUIRE(app.State().readers == 1 && app.State().work == 1 && app.files.refs == 1);
        Ticket ticket{};
        REJECT(TakeWork(app.Data(), ticket), Stale, Expired);
        REJECT(Request(app.Data(), kFirst, denied.Sink(), denied.token), Stale, Expired);
        View view{};
        OK(Read(app.Data(), reader, view));
        REQUIRE(view.width == 2 && view.pixels && Release(app.runtime) == Status::Pending);
        if (order == 0) {
            OK(Release(app.Data(), reader));
            REQUIRE(Pump(app.runtime) == Status::Pending && app.State().work == 1 && !app.State().readers);
            gates.lanes[0].Join();
        } else {
            gates.lanes[0].Join();
            REQUIRE(Pump(app.runtime) == Status::Pending && !app.State().work && app.State().readers == 1);
            OK(Release(app.Data(), reader));
        }
        REQUIRE(app.files.refs == 1 && !app.games);
        app.Finish();
    }
}

void Recreate(Args args) noexcept {
    App old{}, fresh{};
    old.Open(args);
    Receiver previous{}, next{};
    previous.Subscribe(old);
    const Ticket saved = old.Complete();
    old.Finish();
    REQUIRE(previous.outcome == Status::Cancelled && !previous.order);
    fresh.Open(args + 6);
    next.Subscribe(fresh);
    const Ticket current = fresh.Take();
    REQUIRE(current.runtime.id == saved.runtime.id && current.runtime.generation != saved.runtime.generation);
    REQUIRE(current.serial == saved.serial && current.mount == saved.mount &&
            next.token.serial == previous.token.serial);
    REJECT(RunWork(fresh.Data(), saved), Stale, Expired);
    REJECT(Cancel(fresh.Data(), previous.token), Stale, Expired);
    REQUIRE(!fresh.files.Count(File::OnDemand).sizes && fresh.State().work == 1);
    OK(RunWork(fresh.Data(), current));
    fresh.PumpJobs(1);
    fresh.Tick();
    next.Success();
    fresh.Finish();
}

struct Scenario {
    const char* code;
    void (*run)(Args) noexcept;
};
} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc == 13);
    const Scenario cases[] = {
        {"Q01", FullInbox},    {"Q02", DistinctLimits}, {"Q03", ByteLimits}, {"Q04", SharedBlock},  {"Q05", Scope},
        {"Q06", WrongTicket},  {"W01", Duplicate},      {"W02", Overlap},    {"W03", CancelStages}, {"W04", Late},
        {"W05", Fallback},     {"P01", NoFrame},        {"P02", Expire},     {"P03", Cutoff},       {"P04", Nested},
        {"P05", StopDelivery}, {"P06", FailedDelivery}, {"L01", Hold},       {"L02", Sources},      {"L03", Drain},
        {"L04", Recreate}};
    for (const Scenario& scenario : cases) {
        currentCase = scenario.code;
        scenario.run(argv + 1);
        printf("%s=ok\n", currentCase);
    }
#if defined(_WIN32)
    printf("cases=21 workers=concurrent\n");
#else
    printf("cases=21 workers=serial\n");
#endif
    printf("requests=ok\n");
    return 0;
}
