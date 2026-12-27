#include "project/io.hpp"

#include <nova/resources_change.hpp>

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

enum class Point { Queued, Issued, Running, Finished, Posted, Failed, Resident };
const char* scenario = "args";
bool skipDispatch = false;

[[noreturn]] void Fail(int line, const char* check) noexcept {
    fprintf(stderr, "subscribers %s dispatch=%d line %d failed %s\n", scenario, !skipDispatch, line, check);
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
        fprintf(stderr, "actual %u/%u expected %u/%u file=%u guid=%llx offset=%llu\n",
                static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
                static_cast<unsigned>(status), static_cast<unsigned>(fault), static_cast<unsigned>(result.file),
                static_cast<unsigned long long>(result.guid), static_cast<unsigned long long>(result.offset));
        Fail(line, "result");
    }
}
#define OK(call) Expect((call), __LINE__)
#define EXPIRED(call) Expect((call), __LINE__, Status::Stale, Fault::Expired)

constexpr Key kDemand{0xd800000000000001ull, 0, 0, Kind::Texture};
constexpr Key kBlade{0xc300000000000012ull, 0, 0, Kind::Texture};

struct Subscriber {
    Store* store = nullptr;
    Key key{};
    Version version{};
    RequestToken token{};
    Status expected = Status::Pending;
    bool checked = false;
    bool delivered = false;
    bool settled = false;

    void Subscribe(Store& data, Key desired, const Version& mount, Status outcome) noexcept {
        store = &data;
        key = desired;
        version = mount;
        expected = outcome;
        OK(Request(data, key, {this, 19, 7, Alive, Deliver, Settle}, token));
        REQUIRE(token.runtime == version.runtime && token.serial && !checked && !delivered && !settled);
    }

    static bool Alive(void* context, uint64_t owner, uint64_t generation) noexcept {
        auto& self = *static_cast<Subscriber*>(context);
        // Retired subscriptions must be filtered before a game target is even consulted.
        REQUIRE(self.expected == Status::Ok && !self.checked && owner == 19 && generation == 7);
        self.checked = true;
        return true;
    }

    static Status Deliver(void* context, RequestToken token, const Notice& notice) noexcept {
        auto& self = *static_cast<Subscriber*>(context);
        REQUIRE(self.checked && !self.delivered && !self.settled && self.token == token);
        REQUIRE(notice.owner == 19 && notice.generation == 7 && notice.version == self.version &&
                notice.key == self.key);
        OK(notice.result);
        Lease lease{};
        View view{};
        OK(Acquire(*self.store, self.key, self.version, lease));
        OK(Read(*self.store, lease, view));
        REQUIRE(lease.version == self.version && view.pixels && view.width == 2 && view.height == 2);
        if (self.key == kBlade) {
            REQUIRE(view.pixels[0] == 0 && view.pixels[1] == 255);
        }
        OK(Release(*self.store, lease));
        self.delivered = true;
        return Status::Ok;
    }

    static void Settle(void* context, RequestToken token, Status status) noexcept {
        auto& self = *static_cast<Subscriber*>(context);
        REQUIRE(token == self.token && !self.settled && status == self.expected);
        REQUIRE(self.checked == (status == Status::Ok) && self.delivered == self.checked);
        RuntimeInfo info{};
        REQUIRE(QueryRuntime(token.runtime, info) == Status::Ok);
        REQUIRE(info.state == (status == Status::Cancelled ? RuntimeState::Stopping : RuntimeState::InFrame));
        self.settled = true;
    }
};

#if defined(_WIN32)
// Hold the first real pack read open across publication, without depending on a sleep or a worker race.
struct PausedRead {
    Store* store = nullptr;
    Ticket ticket{};
    HANDLE entered = nullptr;
    HANDLE proceed = nullptr;
    HANDLE worker = nullptr;

    static void Before(void* context, File file, uint64_t job, uint64_t offset, uint32_t) noexcept {
        auto& self = *static_cast<PausedRead*>(context);
        REQUIRE(file == File::OnDemand && job == self.ticket.serial);
        if (offset == 0) {
            REQUIRE(SetEvent(self.entered));
            REQUIRE(WaitForSingleObject(self.proceed, 60000) == WAIT_OBJECT_0);
        }
    }

    static DWORD WINAPI Run(void* context) noexcept {
        auto& self = *static_cast<PausedRead*>(context);
        OK(RunWork(*self.store, self.ticket));
        return 0;
    }

    void Begin(Store& data, sample::Files& files, Ticket work) noexcept {
        store = &data;
        ticket = work;
        files.beforeRead = Before;
        files.hookContext = this;
        entered = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        proceed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        REQUIRE(entered && proceed);
        worker = CreateThread(nullptr, 0, Run, this, 0, nullptr);
        REQUIRE(worker && WaitForSingleObject(entered, 60000) == WAIT_OBJECT_0);
    }

    void Finish() const noexcept {
        REQUIRE(SetEvent(proceed) && WaitForSingleObject(worker, 60000) == WAIT_OBJECT_0);
        REQUIRE(CloseHandle(worker) && CloseHandle(entered) && CloseHandle(proceed));
    }
};
#endif

struct App {
    sample::Files first{}, second{};
    ServiceConfig config{};
    RuntimeToken runtime{};
    bool owns = false;
    Version before{}, after{};
    Change change{};
    Subscriber raw{}, slice{}, deferred{}, fresh{};
    Ticket old{};
    uint32_t games = 0;
    bool posted = false;
#if defined(_WIN32)
    PausedRead running{};
#endif

    static Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
        auto& app = *static_cast<App*>(context);
        return ResourceService(&app.config, token, stage, app.owns);
    }

    Store& Data() const noexcept {
        REQUIRE(owns && config.store);
        return *config.store;
    }

    Stats State() const noexcept {
        Stats stats{};
        OK(Inspect(Data(), stats));
        return stats;
    }

    void Prepare(const char* const* args) noexcept {
        MountInput a{}, b{};
        REQUIRE(sample::Parse(args, first, a) && sample::Parse(args + 6, second, b));
        REQUIRE(a.delivery != b.delivery && a.compatibility == b.compatibility);
        config.supports = sample::Supports;
        const RuntimeConfig services{this, Lifecycle};
        REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(services), &services, runtime) == Status::Ok);
        REQUIRE(Start(runtime) == Status::Ok);
        MountInfo info{};
        OK(Mount(Data(), a, info));
        REQUIRE(info.startup == 2 && info.onDemand == 65 && first.refs == 1);
        before = info.version;
        OK(EnableChanges(Data(), 1));
        OK(QueueChange(Data(), before, b, change));
        Revision revision{};
        for (uint32_t step = 0; step < 4; ++step) {
            const Status status = Pump(runtime);
            REQUIRE(status == Status::Pending || status == Status::Ok);
            OK(InspectChange(Data(), change, revision));
            if (revision.phase == Phase::Ready) {
                break;
            }
        }
        REQUIRE(revision.phase == Phase::Ready && revision.before == before && revision.after == Version{});
        OK(Current(Data(), info));
        REQUIRE(info.version == before && second.refs == 1);
    }

    Ticket Take(const Version& version) const noexcept {
        Ticket ticket{};
        OK(TakeWork(Data(), ticket));
        REQUIRE(ticket.runtime == runtime && ticket.mount == version.mount && ticket.serial);
        return ticket;
    }

    void DrainOne() const noexcept {
        uint32_t done = 0;
        OK(PumpReads(Data(), 1, done));
        REQUIRE(done == 1);
    }

    void StageOld(Point point) noexcept {
        const Key key = point == Point::Resident ? kBlade : kDemand;
        const Status outcome = skipDispatch ? Status::Cancelled : Status::Stale;
        raw.Subscribe(Data(), key, before, outcome);
        slice.Subscribe(Data(), {key.guid, 7, 1, Kind::Texture}, before, outcome);
        REQUIRE(raw.token != slice.token && State().receipts == 2);
        posted = point == Point::Posted || point == Point::Failed || point == Point::Resident;
        if (point == Point::Resident) {
            REQUIRE(State().work == 0);
            return;
        }
        REQUIRE(State().work == 1 && State().scratch == 80);
        if (point == Point::Queued) {
            return;
        }
        old = Take(before);
        if (point == Point::Issued) {
            return;
        }
#if defined(_WIN32)
        if (point == Point::Running) {
            running.Begin(Data(), first, old);
            return;
        }
#endif
        if (point == Point::Failed) {
            first.corrupt = File::OnDemand;
            first.at = 0;
        }
        OK(RunWork(Data(), old));
        if (point == Point::Finished) {
            // With a maintenance limit of one, only one completed job can be drained before publication.
            deferred.Subscribe(Data(), {kDemand.guid + 1, 0, 0, Kind::Texture}, before, outcome);
            OK(RunWork(Data(), Take(before)));
            REQUIRE(State().work == 2 && State().scratch == 160 && State().receipts == 3);
        }
        if (posted) {
            DrainOne();
            Description description{};
            OK(Describe(Data(), key, description));
            REQUIRE(description.resident == (point == Point::Posted));
        }
    }

    FrameToken Publish() noexcept {
        FrameToken frame{};
        REQUIRE(BeginFrame(runtime, {1, false}, frame) == Status::Unavailable);
        REQUIRE(frame == FrameToken{} && !raw.settled && !slice.settled);
        REQUIRE(BeginFrame(runtime, {1}, frame) == Status::Ok && frame.frameId == 1);
        Revision revision{};
        MountInfo snapshot{};
        OK(InspectChange(Data(), change, revision));
        OK(FrameMount(Data(), frame, snapshot));
        after = snapshot.version;
        REQUIRE(revision.phase == Phase::Published && revision.before == before && revision.after == after);
        REQUIRE(revision.effective == frame && after.mount > before.mount && after.revision != before.revision);
        REQUIRE(!raw.settled && !slice.settled && !deferred.settled && first.refs == 1);
        REQUIRE(State().receipts == (deferred.store ? 3u : 2u));
        REQUIRE(first.cancels == 0);
        EXPIRED(Cancel(Data(), raw.token));
        EXPIRED(Cancel(Data(), slice.token));
        REQUIRE(!raw.settled && !slice.settled);
        Ticket empty{};
        Expect(TakeWork(Data(), empty), __LINE__, Status::Pending);
        REQUIRE(empty == Ticket{});
        return frame;
    }

    static Status Game(void* context, const FrameView& view) noexcept {
        auto& app = *static_cast<App*>(context);
        ++app.games;
        REQUIRE(view.token.runtime == app.runtime && view.token.frameId == app.games);
        // Only completions posted before the successful begin are eligible for this dispatch.
        const bool expired = app.posted || app.games > 1;
        REQUIRE(app.raw.settled == expired && app.slice.settled == expired);
        REQUIRE(app.deferred.settled == (app.deferred.store && expired));
        REQUIRE(app.fresh.settled == (app.games > 1));
        MountInfo snapshot{};
        OK(FrameMount(app.Data(), view.token, snapshot));
        REQUIRE(snapshot.version == app.after);
        return Status::Ok;
    }

    void CloseFrame(FrameToken frame) noexcept {
        if (!skipDispatch) {
            REQUIRE(DispatchFrame(runtime, frame, {this, Game}) == Status::Ok);
        }
        FrameReport report{};
        REQUIRE(EndFrame(runtime, frame, report) == Status::Ok && report.closed && report.token == frame);
        REQUIRE(report.entered == !skipDispatch);
    }

    void DispatchNext() noexcept {
        FrameToken frame{};
        REQUIRE(BeginFrame(runtime, {games + 1u}, frame) == Status::Ok);
        CloseFrame(frame);
    }

    void ReturnOld(Point point) noexcept {
        REQUIRE(first.refs == 1 && State().work == 1 && State().scratch == 80);
        if (point == Point::Issued) {
            OK(RunWork(Data(), old));
            REQUIRE(first.Count(File::OnDemand).sizes == 0 && first.Count(File::OnDemand).reads == 0);
        }
#if defined(_WIN32)
        if (point == Point::Running) {
            REQUIRE(first.cancels == 1 && first.cancelledJob == old.serial);
            running.Finish();
        }
#endif
        DrainOne();
        EXPIRED(RunWork(Data(), old));
        REQUIRE(State().late == 1);
    }

    void Exercise(Point point, const char* const* args) noexcept {
        Prepare(args);
        StageOld(point);
        CloseFrame(Publish());
        const bool outstanding = point == Point::Issued || point == Point::Running;
        const bool pending = outstanding || point == Point::Finished;
        REQUIRE(State().work == (pending ? 1u : 0u) && State().scratch == (pending ? 80u : 0u));
        if (skipDispatch) {
            REQUIRE(!games && !raw.settled && !slice.settled && !deferred.settled);
            REQUIRE(RequestStop(runtime) == Status::Ok);
            if (outstanding) {
                REQUIRE(Pump(runtime) == Status::Pending && raw.settled && slice.settled);
                ReturnOld(point);
            }
        } else {
            if (point == Point::Finished) {
                DrainOne();
                REQUIRE(State().late == 1 && !State().work && !State().scratch && !deferred.settled);
            }
            // Reuse the same owner, generation and key on the new mount before returning old work.
            fresh.Subscribe(Data(), raw.key, after, Status::Ok);
            REQUIRE(fresh.token != raw.token && fresh.token != slice.token);
            if (raw.key == kDemand) {
                const Ticket replacement = Take(after);
                REQUIRE(replacement != old);
                OK(RunWork(Data(), replacement));
                DrainOne();
            }
            DispatchNext();
            EXPIRED(Cancel(Data(), raw.token));
            EXPIRED(Cancel(Data(), slice.token));
            EXPIRED(Cancel(Data(), fresh.token));
            if (outstanding) {
                ReturnOld(point);
            }
            REQUIRE(Pump(runtime) == Status::Ok);
            DispatchNext();
            const Stats stats = State();
            REQUIRE(!stats.work && !stats.receipts && !stats.readers && !stats.retired && !stats.reserved &&
                    !stats.scratch);
            REQUIRE(stats.readsStarted == stats.readsFinished && !first.refs && second.refs == 1);
            REQUIRE(games == 3 && fresh.delivered);
            REQUIRE(RequestStop(runtime) == Status::Ok);
        }
        REQUIRE(Pump(runtime) == Status::Ok && !owns && !config.store && raw.settled && slice.settled);
        REQUIRE(deferred.settled == (point == Point::Finished));
        REQUIRE(first.cancels == (point == Point::Running ? 1u : 0u) && !second.cancels);
        REQUIRE(!first.refs && !second.refs && first.retains == first.releases && second.retains == second.releases);
        RuntimeFailures failures{};
        REQUIRE(QueryFailures(runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        REQUIRE(failures.first.point == FailurePoint::None && !failures.drainErrors);
        REQUIRE(Release(runtime) == Status::Ok);
    }
};
} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc == 13);
    constexpr struct {
        const char* name;
        Point point;
    } cases[] = {{"queued", Point::Queued},     {"issued", Point::Issued},
#if defined(_WIN32)
                 {"running", Point::Running},
#endif
                 {"finished", Point::Finished}, {"posted", Point::Posted},
                 {"failed", Point::Failed},     {"resident", Point::Resident}};
    for (const auto& item : cases) {
        scenario = item.name;
        for (uint32_t skip = 0; skip < 2; ++skip) {
            skipDispatch = skip != 0;
            App app{};
            app.Exercise(item.point, argv + 1);
        }
    }
    printf("subscribers=ok\n");
    return 0;
}
