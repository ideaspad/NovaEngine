#include "project/io.hpp"

#include <nova/resources_change.hpp>

#include <stdio.h>
#include <stdlib.h>

namespace nova::resources {
namespace {

constexpr Key kBlade{0xc300000000000012ull, 7, 1, Kind::Texture};
constexpr Key kSample{0xd800000000000001ull, 7, 1, Kind::Texture};
constexpr Key kOther{0xd800000000000002ull, 7, 1, Kind::Texture};

void Require(bool valid, int line, const char* call) noexcept {
    if (!valid) {
        fprintf(stderr, "late.cpp:%d failed %s\n", line, call);
        exit(1);
    }
}
#define NOVA_REQUIRE(call) Require((call), __LINE__, #call)

void VerifyBlade(Store& store, const Lease& lease, bool green) noexcept {
    View view{};
    NOVA_REQUIRE(lease.key == kBlade && Read(store, lease, view).status == Status::Ok);
    NOVA_REQUIRE(view.bytes == 80 && view.pixels && view.width == 2 && view.height == 2);
    NOVA_REQUIRE(view.pixels[0] == (green ? 0 : 255) && view.pixels[1] == (green ? 255 : 0));
    NOVA_REQUIRE(!view.pixels[2] && view.pixels[3] == 255);
}

struct Subscription {
    RequestToken token{};
    uint32_t delivered = 0;
    uint32_t settled = 0;

    static bool Alive(void*, uint64_t owner, uint64_t generation) noexcept {
        return owner == 12 && generation == 21;
    }

    static Status Deliver(void* context, RequestToken token, const Notice& notice) noexcept {
        auto& sink = *static_cast<Subscription*>(context);
        NOVA_REQUIRE(!sink.delivered && !sink.settled && token == sink.token);
        NOVA_REQUIRE(notice.key == kSample && notice.result.status == Status::Ok);
        ++sink.delivered;
        return Status::Ok;
    }

    static void Settle(void* context, RequestToken token, Status status) noexcept {
        auto& sink = *static_cast<Subscription*>(context);
        NOVA_REQUIRE(!sink.settled && token == sink.token);
        NOVA_REQUIRE(status == (sink.delivered ? Status::Ok : Status::Cancelled));
        ++sink.settled;
    }

    Ticket Issue(Store& store, const Key& key) noexcept {
        const Listener listener{this, 12, 21, Alive, Deliver, Settle};
        NOVA_REQUIRE(Request(store, key, listener, token).status == Status::Ok);
        Ticket ticket{};
        NOVA_REQUIRE(TakeWork(store, ticket).status == Status::Ok && ticket.serial);
        return ticket;
    }
};

enum class Event { None, Retain, Read, Release, Size, Retired, Cascade };

struct Host {
    sample::Files original{};
    sample::Files candidate{};
    MountInput first{};
    MountInput next{};
    Source prior{};
    Source source{};
    ServiceConfig config{};
    bool owns = false;
    RuntimeToken runtime{};
    MountInfo base{};
    Change change{};
    Batch batch{};
    Lease held{};
    Lease nested{};
    Event event = Event::None;
    File trigger = File::None;
    uint32_t hits = 0;
    uint32_t sizesAfterStop = 0;
    uint32_t readsAfterStop = 0;

    Store& Data() noexcept {
        NOVA_REQUIRE(config.store);
        return *config.store;
    }

    void StopInside(Event where) noexcept {
        if (event != where || hits) {
            return;
        }
        ++hits;
        MountInfo info{};
        NOVA_REQUIRE(Current(Data(), info).status == Status::Reentrant);
        NOVA_REQUIRE(RequestStop(runtime) == Status::Ok);
        // A maintenance callback cannot pump recursively. A plain queue or cancel
        // callback may advance shutdown, but the resource operation still owns the store.
        const bool external = where == Event::Retain || where == Event::Release;
        NOVA_REQUIRE(Pump(runtime) == (external ? Status::Pending : Status::Reentrant));
        const bool shared = where == Event::Retired || where == Event::Cascade;
        NOVA_REQUIRE(candidate.refs == 1 && original.refs == (shared ? 2u : 1u) && config.store);
        NOVA_REQUIRE(Release(Data(), nested).status == Status::Ok && nested == Lease{});
        NOVA_REQUIRE(Current(Data(), info).status == Status::Reentrant);
    }

    static Host& Owner(void* context) noexcept {
        return *static_cast<Host*>(static_cast<sample::Files*>(context)->hookContext);
    }

    static Status Retaining(void* context) noexcept {
        Host& host = Owner(context);
        const Status status = host.source.retain(context);
        NOVA_REQUIRE(status == Status::Ok);
        host.StopInside(Event::Retain);
        return status;
    }

    static void Releasing(void* context) noexcept {
        Host& host = Owner(context);
        NOVA_REQUIRE(host.owns && host.config.store);
        host.StopInside(Event::Release);
        host.source.release(context);
    }

    static void Retiring(void* context) noexcept {
        Host& host = Owner(context);
        NOVA_REQUIRE(host.owns && host.config.store);
        host.StopInside(host.event == Event::Cascade ? Event::Cascade : Event::Retired);
        host.prior.release(context);
    }

    static Status Sizing(void* context, File file, uint64_t& bytes) noexcept {
        Host& host = Owner(context);
        const Status result = host.source.size(context, file, bytes);
        if (host.hits) {
            ++host.sizesAfterStop;
        } else if (file == host.trigger) {
            host.StopInside(Event::Size);
        }
        return result;
    }

    static void Reading(void* context, File file, uint64_t, uint64_t, uint32_t) noexcept {
        auto& host = *static_cast<Host*>(context);
        if (host.hits) {
            ++host.readsAfterStop;
        } else if (file == host.trigger) {
            host.StopInside(Event::Read);
        }
    }

    void Parse(const char* const* args) noexcept {
        NOVA_REQUIRE(sample::Parse(args, original, first));
        NOVA_REQUIRE(sample::Parse(args + 6, candidate, next));
        NOVA_REQUIRE(first.delivery != next.delivery && first.compatibility == next.compatibility);
        prior = first.source;
        original.hookContext = this;
        first.source.release = Retiring;
        source = next.source;
        next.source.size = Sizing;
        next.source.retain = Retaining;
        next.source.release = Releasing;
        candidate.hookContext = this;
        candidate.beforeRead = Reading;
        config.supports = sample::Supports;
    }

    static Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
        Host& host = *static_cast<Host*>(context);
        return ResourceService(&host.config, token, stage, host.owns);
    }

    void StartHost() noexcept {
        runtime = {};
        NOVA_REQUIRE(!owns && !config.store);
        const RuntimeConfig service{this, Lifecycle};
        NOVA_REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(service), &service, runtime) == Status::Ok);
        NOVA_REQUIRE(Start(runtime) == Status::Ok && owns);
        base = {};
        NOVA_REQUIRE(Mount(Data(), first, base).status == Status::Ok);
        NOVA_REQUIRE(EnableChanges(Data(), 1).status == Status::Ok);
        NOVA_REQUIRE(base.version.runtime == runtime && original.refs == 1 && !candidate.refs);
    }

    void Prepare(const char* const* args) noexcept {
        Parse(args);
        StartHost();
        // Loading and tracking this texture forces the candidate to visit OnDemand.
        Subscription sink{};
        NOVA_REQUIRE(RunWork(Data(), sink.Issue(Data(), kSample)).status == Status::Ok);
        uint32_t processed = 0;
        NOVA_REQUIRE(PumpReads(Data(), 1, processed).status == Status::Ok && processed == 1);
        FrameReport frame{};
        NOVA_REQUIRE(RunHeadlessFrame(runtime, {1}, {}, frame) == Status::Ok && frame.closed);
        NOVA_REQUIRE(sink.delivered == 1 && sink.settled == 1);
        NOVA_REQUIRE(Track(Data(), {kSample}, batch).status == Status::Ok);
        NOVA_REQUIRE(Acquire(Data(), kBlade, base.version, held).status == Status::Ok);
        VerifyBlade(Data(), held, false);
    }

    Revision InspectTicket() noexcept {
        Revision row{};
        NOVA_REQUIRE(InspectChange(Data(), change, row).status == Status::Ok);
        NOVA_REQUIRE(row.ticket == change && row.before == base.version);
        if (row.phase != Phase::Published) {
            NOVA_REQUIRE(row.after == Version{} && row.effective == FrameToken{});
        }
        return row;
    }

    void Queue() noexcept {
        NOVA_REQUIRE(QueueChange(Data(), base.version, next, change).status == Status::Ok);
        NOVA_REQUIRE(change.runtime == runtime && change.serial && candidate.refs == 1);
        NOVA_REQUIRE(InspectTicket().phase == Phase::Directory);
    }

    void Advance(Phase goal) noexcept {
        for (unsigned step = 0; step < 32; ++step) {
            const Revision row = InspectTicket();
            if (row.phase == goal) {
                return;
            }
            NOVA_REQUIRE(row.phase == Phase::Directory || row.phase == Phase::Startup || row.phase == Phase::OnDemand);
            NOVA_REQUIRE(row.result.status == Status::Pending);
            const Status result = Pump(runtime);
            NOVA_REQUIRE(result == Status::Pending || result == Status::Ok);
        }
        NOVA_REQUIRE(false);
    }

    void Wait(uint32_t readers, uint32_t work = 0) noexcept {
        NOVA_REQUIRE(RequestStop(runtime) == Status::Ok);
        NOVA_REQUIRE(Pump(runtime) == Status::Pending && nova::Release(runtime) == Status::Pending);
        RuntimeInfo state{};
        NOVA_REQUIRE(QueryRuntime(runtime, state) == Status::Ok && state.state == RuntimeState::Stopping);
        NOVA_REQUIRE(state.stopRequested && state.firstError == Status::Ok);
        Stats stats{};
        NOVA_REQUIRE(Inspect(Data(), stats).status == Status::Ok);
        NOVA_REQUIRE(stats.readers == readers && stats.work == work && !stats.receipts);
        if (!work) {
            NOVA_REQUIRE(!stats.reserved && !stats.scratch);
        }
    }

    void Finish() noexcept {
        NOVA_REQUIRE(Pump(runtime) == Status::Ok && !config.store && !owns);
        RuntimeInfo info{};
        NOVA_REQUIRE(QueryRuntime(runtime, info) == Status::Ok && info.state == RuntimeState::Stopped);
        NOVA_REQUIRE(info.firstError == Status::Ok && info.cleanupError == Status::Ok);
        NOVA_REQUIRE(!original.refs && !candidate.refs);
        NOVA_REQUIRE(original.retains == original.releases && candidate.retains == candidate.releases);
        NOVA_REQUIRE(RequestStop(runtime) == Status::Ok && Pump(runtime) == Status::Ok);
        NOVA_REQUIRE(nova::Release(runtime) == Status::Ok && nova::Release(runtime) == Status::Stale);
    }

    void CheckUnpublished(Phase expected) noexcept {
        Wait(1);
        NOVA_REQUIRE(original.refs == 1 && !candidate.refs && candidate.retains == 1);
        MountInfo current{};
        NOVA_REQUIRE(Current(Data(), current).status == Status::Ok && current.version == base.version);
        if (change.serial) {
            const Revision row = InspectTicket();
            NOVA_REQUIRE(row.phase == expected);
            if (expected == Phase::Cancelled) {
                NOVA_REQUIRE(row.result.status == Status::Cancelled);
            } else {
                NOVA_REQUIRE(row.result.status != Status::Ok && row.result.file == File::OnDemand);
            }
        }
        Lease denied{};
        NOVA_REQUIRE(Acquire(Data(), kBlade, base.version, denied).status == Status::Stale);
        NOVA_REQUIRE(Retain(Data(), held, denied).status == Status::Stale && denied == Lease{});
        Change rejected{};
        NOVA_REQUIRE(QueueChange(Data(), base.version, next, rejected).status == Status::Stale);
        NOVA_REQUIRE(rejected == Change{} && candidate.retains == 1);
        Wait(1);
        VerifyBlade(Data(), held, false);
        NOVA_REQUIRE(Release(Data(), held).status == Status::Ok);
        Finish();
    }

    Version Publish(const MountInput& target, uint64_t time) noexcept {
        Advance(Phase::Ready);
        FrameReport report{};
        NOVA_REQUIRE(RunHeadlessFrame(runtime, {time}, {}, report) == Status::Ok && report.closed);
        const Revision row = InspectTicket();
        NOVA_REQUIRE(row.phase == Phase::Published && row.effective == report.token);
        NOVA_REQUIRE(row.after.runtime == runtime && row.after != base.version && row.result.status == Status::Ok);
        MountInfo frame{};
        NOVA_REQUIRE(FrameMount(Data(), report.token, frame).status == Status::Ok);
        NOVA_REQUIRE(frame.version == row.after && frame.delivery == target.delivery);
        return row.after;
    }
};

void StopAt(const char* const* args, Phase phase) noexcept {
    Host host{};
    host.Prepare(args);
    host.Queue();
    NOVA_REQUIRE(SetSuspended(host.runtime, true) == Status::Ok);
    if (phase == Phase::Rejected) {
        host.candidate.failRead = File::OnDemand;
    }
    if (phase == Phase::Cancelled) {
        host.Advance(Phase::Ready);
        NOVA_REQUIRE(CancelChange(host.Data(), host.change).status == Status::Ok);
    } else {
        host.Advance(phase);
    }
    if (phase == Phase::Ready) {
        NOVA_REQUIRE(Pump(host.runtime) == Status::Ok && host.InspectTicket().phase == Phase::Ready);
        NOVA_REQUIRE(host.candidate.Count(File::OnDemand).reads);
    }
    const Phase terminal = phase == Phase::Rejected ? Phase::Rejected : Phase::Cancelled;
    host.CheckUnpublished(terminal);
    printf("suspended stop phase=%u terminal=%u\n", static_cast<unsigned>(phase), static_cast<unsigned>(terminal));
}

uint32_t StopFromSource(const char* const* args, Event event, File file = File::None, bool opening = false) noexcept {
    Host host{};
    host.Prepare(args);
    NOVA_REQUIRE(AcquireBatch(host.Data(), host.batch, host.nested).status == Status::Ok);
    host.event = event;
    host.trigger = file;
    if (event == Event::Retain) {
        NOVA_REQUIRE(QueueChange(host.Data(), host.base.version, host.next, host.change).status == Status::Cancelled);
        NOVA_REQUIRE(host.change == Change{});
    } else {
        host.Queue();
        if (event == Event::Release) {
            host.Advance(Phase::Ready);
            NOVA_REQUIRE(CancelChange(host.Data(), host.change).status == Status::Ok);
        } else {
            if (file == File::Startup || file == File::OnDemand) {
                host.Advance(file == File::Startup ? Phase::Startup : Phase::OnDemand);
            }
            if (opening) {
                FrameToken frame{};
                NOVA_REQUIRE(BeginFrame(host.runtime, {2}, frame) == Status::Cancelled && frame == FrameToken{});
            } else {
                NOVA_REQUIRE(Pump(host.runtime) == Status::Cancelled);
            }
        }
    }
    NOVA_REQUIRE(host.hits == 1 && host.nested == Lease{});
    host.CheckUnpublished(Phase::Cancelled);
    printf("nested stop event=%u file=%u opening=%d furtherSizes=%u furtherReads=%u\n", static_cast<unsigned>(event),
           static_cast<unsigned>(file), opening, host.sizesAfterStop, host.readsAfterStop);
    return host.sizesAfterStop + host.readsAfterStop;
}

// A is both the retired source and the target of a second change. Its first
// release asks to stop before maintenance has read anything for that change.
void StopRetiring(const char* const* args) noexcept {
    Host host{};
    host.Prepare(args);
    host.Queue();
    const Version version = host.Publish(host.next, 2);
    const FrameToken published = host.InspectTicket().effective;
    NOVA_REQUIRE(Current(host.Data(), host.base).status == Status::Ok && host.base.version == version);
    NOVA_REQUIRE(AcquireBatch(host.Data(), host.batch, host.nested).status == Status::Ok);
    NOVA_REQUIRE(Release(host.Data(), host.held).status == Status::Ok);
    NOVA_REQUIRE(Acquire(host.Data(), kBlade, version, host.held).status == Status::Ok);
    host.change = {};
    host.event = Event::Retired;
    NOVA_REQUIRE(QueueChange(host.Data(), version, host.first, host.change).status == Status::Ok);
    NOVA_REQUIRE(host.original.refs == 2 && !host.hits);
    const sample::Counts before = host.original.Count(File::Delivery);
    FrameToken frame{};
    NOVA_REQUIRE(BeginFrame(host.runtime, {3}, frame) == Status::Cancelled && frame == FrameToken{});
    host.Wait(1);
    const sample::Counts after = host.original.Count(File::Delivery);
    NOVA_REQUIRE(before.sizes == after.sizes && before.reads == after.reads);
    NOVA_REQUIRE(host.hits == 1 && !host.original.refs && host.original.releases == 2 && host.candidate.refs == 1);
    NOVA_REQUIRE(host.InspectTicket().phase == Phase::Cancelled);
    MountInfo last{};
    NOVA_REQUIRE(FrameMount(host.Data(), published, last).status == Status::Ok && last.version == version);
    VerifyBlade(host.Data(), host.held, true);
    NOVA_REQUIRE(Release(host.Data(), host.held).status == Status::Ok);
    host.Finish();
    printf("retired stop releases=2 furtherReads=0 lastFrame=preserved\n");
}

// Draining A3 visits B2 before A1. A1's release returns the last reader of B2
// after its turn. The next pump must still own the store to release B2 safely.
void StopThreeVersions(const char* const* args) noexcept {
    Host host{};
    host.Prepare(args);
    host.Queue();
    const Version second = host.Publish(host.next, 2);
    NOVA_REQUIRE(Acquire(host.Data(), kBlade, second, host.nested).status == Status::Ok);
    NOVA_REQUIRE(Current(host.Data(), host.base).status == Status::Ok && host.base.version == second);
    host.change = {};
    NOVA_REQUIRE(QueueChange(host.Data(), second, host.first, host.change).status == Status::Ok);
    const Version third = host.Publish(host.first, 3);
    NOVA_REQUIRE(third.mount != host.held.version.mount && third.revision == host.held.version.revision);
    Lease latest{};
    NOVA_REQUIRE(Acquire(host.Data(), kBlade, third, latest).status == Status::Ok);
    host.event = Event::Cascade;
    host.Wait(3);
    NOVA_REQUIRE(!host.hits && host.original.refs == 2 && host.candidate.refs == 1);
    VerifyBlade(host.Data(), host.held, false);
    VerifyBlade(host.Data(), host.nested, true);
    VerifyBlade(host.Data(), latest, false);
    NOVA_REQUIRE(Release(host.Data(), host.held).status == Status::Ok);
    NOVA_REQUIRE(Release(host.Data(), latest).status == Status::Ok);
    NOVA_REQUIRE(!host.hits && host.original.refs == 2);
    host.Wait(0);
    NOVA_REQUIRE(host.hits == 1 && host.nested == Lease{} && host.owns);
    NOVA_REQUIRE(host.original.refs == 1 && host.candidate.refs == 1 && !host.candidate.releases);
    host.Finish();
    NOVA_REQUIRE(host.original.releases == 2 && host.candidate.releases == 1);
    printf("three versions readers=3/0 pendingAtZero=1 finalReleases=3\n");
}

void StopPublished(const char* const* args, bool oldFirst) noexcept {
    Host host{};
    host.Prepare(args);
    const Lease expired = host.held;
    Subscription sink{};
    const Ticket ticket = sink.Issue(host.Data(), kOther);
    const uint64_t reads = host.original.Count(File::OnDemand).reads;
    host.Queue();
    const Version version = host.Publish(host.next, 2);
    NOVA_REQUIRE(Check(host.Data(), host.held, version).status == Status::Stale);
    Lease fresh{};
    NOVA_REQUIRE(Acquire(host.Data(), kBlade, version, fresh).status == Status::Ok);
    host.Wait(2, 1);
    NOVA_REQUIRE(host.original.refs == 1 && host.candidate.refs == 1);
    NOVA_REQUIRE(sink.settled == 1 && !sink.delivered && host.InspectTicket().phase == Phase::Published);
    VerifyBlade(host.Data(), host.held, false);
    VerifyBlade(host.Data(), fresh, true);
    Lease& first = oldFirst ? host.held : fresh;
    Lease& last = oldFirst ? fresh : host.held;
    NOVA_REQUIRE(Release(host.Data(), first).status == Status::Ok && first == Lease{});
    host.Wait(1, 1);
    NOVA_REQUIRE(host.original.refs == 1 && host.candidate.refs == 1);
    VerifyBlade(host.Data(), last, oldFirst);
    if (oldFirst) {
        // Even with no remaining readers the issued ticket still owns the old source.
        NOVA_REQUIRE(Release(host.Data(), last).status == Status::Ok);
        host.Wait(0, 1);
        NOVA_REQUIRE(host.original.refs == 1 && host.candidate.refs == 1);
    }
    NOVA_REQUIRE(RunWork(host.Data(), ticket).status == Status::Ok);
    if (!oldFirst) {
        // Conversely the old lease survives the return of that ticket.
        host.Wait(1);
        NOVA_REQUIRE(host.original.refs == 1 && host.candidate.refs == 1);
        VerifyBlade(host.Data(), last, false);
        NOVA_REQUIRE(Release(host.Data(), last).status == Status::Ok && host.original.refs == 1);
    }
    host.Finish();
    NOVA_REQUIRE(host.original.Count(File::OnDemand).reads == reads && sink.settled == 1 && !sink.delivered);

    // Reuse precisely the same configuration and sources, including local serials.
    const Change previous = host.change;
    host.StartHost();
    NOVA_REQUIRE(host.runtime != previous.runtime && RunWork(host.Data(), ticket).status == Status::Stale);
    View view{};
    NOVA_REQUIRE(Read(host.Data(), expired, view).status == Status::Stale);
    Selection selection{};
    NOVA_REQUIRE(Selected(host.Data(), host.batch, selection).status == Status::Stale);
    host.change = {};
    host.Queue();
    Revision stale{};
    NOVA_REQUIRE(InspectChange(host.Data(), previous, stale).status == Status::Stale);
    NOVA_REQUIRE(CancelChange(host.Data(), previous).status == Status::Stale);
    const Version restarted = host.Publish(host.next, 2);
    Lease current{};
    NOVA_REQUIRE(Acquire(host.Data(), kBlade, restarted, current).status == Status::Ok);
    VerifyBlade(host.Data(), current, true);
    NOVA_REQUIRE(Release(host.Data(), current).status == Status::Ok);
    NOVA_REQUIRE(RequestStop(host.runtime) == Status::Ok);
    host.Finish();
    printf("published oldFirst=%d readers=2/1/0 lateReads=0 restart=ok\n", oldFirst);
}

void Run(const char* const* args) noexcept {
    constexpr Phase kPhases[]{Phase::Directory, Phase::Startup,   Phase::OnDemand,
                              Phase::Ready,     Phase::Cancelled, Phase::Rejected};
    for (Phase phase : kPhases) {
        StopAt(args, phase);
    }
    uint32_t postStop = StopFromSource(args, Event::Retain);
    postStop += StopFromSource(args, Event::Release);
    constexpr File kFiles[]{File::Delivery, File::Catalog, File::Startup, File::OnDemand};
    for (File file : kFiles) {
        postStop += StopFromSource(args, Event::Read, file);
        postStop += StopFromSource(args, Event::Read, file, true);
        postStop += StopFromSource(args, Event::Size, file);
        postStop += StopFromSource(args, Event::Size, file, true);
    }
    StopRetiring(args);
    StopThreeVersions(args);
    StopPublished(args, true);
    StopPublished(args, false);
    NOVA_REQUIRE(!postStop);
}

#undef NOVA_REQUIRE
} // namespace
} // namespace nova::resources

int main(int argc, char** argv) {
    if (argc != 13) {
        fprintf(stderr, "late.cpp expected six arguments each for 65 and 65B\n");
        return 1;
    }
    nova::resources::Run(argv + 1);
    printf("late=ok\n");
    return 0;
}
