#include "project/io.hpp"

#include <nova/services.hpp>
#include <nova/world.hpp>
#include <nova/world_resources_bridge.hpp>

#include <stdio.h>
#include <stdlib.h>

namespace nova::resources {
namespace {

constexpr uint64_t kFiles = 1;
constexpr uint64_t kResources = 2;
constexpr uint64_t kWorld = 3;
constexpr uint64_t kApp = 4;
constexpr Key kBlade{0xc300000000000012ull, 7, 1, Kind::Texture};
constexpr Key kSample{0xd800000000000001ull, 7, 1, Kind::Texture};
constexpr world::TextureKey kImage{kBlade.guid, kBlade.localId, 1};

// These checks run in Release, including inside service and listener callbacks.
void Require(bool valid, int line, const char* call) noexcept {
    if (!valid) {
        fprintf(stderr, "lifecycle.cpp:%d failed %s\n", line, call);
        exit(1);
    }
}
#define NOVA_REQUIRE(call) Require((call), __LINE__, #call)

void VerifyView(Store& store, const Lease& reader) noexcept {
    View view{};
    NOVA_REQUIRE(Read(store, reader, view).status == Status::Ok);
    NOVA_REQUIRE(view.data && view.bytes == 80 && view.pixels && view.width == 2 && view.height == 2);
    NOVA_REQUIRE(!view.x && !view.y && view.sliceWidth == 1 && view.sliceHeight == 1);
    NOVA_REQUIRE(view.pixels[0] == 255 && !view.pixels[1] && !view.pixels[2] && view.pixels[3] == 255);
}

Stats Counters(Store& store) noexcept {
    Stats stats{};
    NOVA_REQUIRE(Inspect(store, stats).status == Status::Ok);
    return stats;
}

// A one-field component for each of the two Worlds. Its retained snapshot
// survives retirement of the live component when WorldService gets Cancel.
struct Images {
    world::Field values[2]{};
    uint32_t prepared = 0;
    uint32_t retired = 0;

    static Status Prepare(void* context, const void* previous, const world::Field* fields, uint32_t count, void*& fresh,
                          uint64_t&) noexcept {
        Images& images = *static_cast<Images*>(context);
        NOVA_REQUIRE(!previous && count == 1 && fields && images.prepared < 2);
        NOVA_REQUIRE(fields[0].id == 1 && fields[0].kind == world::FieldKind::Texture && fields[0].texture == kImage);
        world::Field& field = images.values[images.prepared++];
        field = fields[0];
        fresh = &field;
        return Status::Ok;
    }

    static Status Fields(void*, const void* object, const world::Field*& out, uint32_t& count) noexcept {
        out = static_cast<const world::Field*>(object);
        count = 1;
        return Status::Ok;
    }

    static void Retire(void* context, void* object) noexcept {
        Images& images = *static_cast<Images*>(context);
        world::Field& field = *static_cast<world::Field*>(object);
        NOVA_REQUIRE(field.id == 1);
        field = {};
        ++images.retired;
    }
};

struct Receipt {
    RequestToken token{};
    Store* store = nullptr;
    Version version{};
    uint32_t deliveries = 0;
    uint32_t settlements = 0;
    Status settled = Status::Pending;

    static bool Alive(void* context, uint64_t owner, uint64_t generation) noexcept {
        const Receipt& receipt = *static_cast<Receipt*>(context);
        return owner == 17 && generation == receipt.version.runtime.generation;
    }

    static Status Deliver(void* context, RequestToken request, const Notice& notice) noexcept {
        Receipt& receipt = *static_cast<Receipt*>(context);
        NOVA_REQUIRE(request == receipt.token && !receipt.deliveries && !receipt.settlements);
        NOVA_REQUIRE(Alive(context, notice.owner, notice.generation) && notice.version == receipt.version);
        NOVA_REQUIRE(notice.key == kSample && notice.result.status == Status::Ok);
        Lease lease{};
        NOVA_REQUIRE(Acquire(*receipt.store, notice.key, notice.version, lease).status == Status::Ok);
        VerifyView(*receipt.store, lease);
        NOVA_REQUIRE(Release(*receipt.store, lease).status == Status::Ok);
        ++receipt.deliveries;
        return Status::Ok;
    }

    static void Settle(void* context, RequestToken request, Status status) noexcept {
        Receipt& receipt = *static_cast<Receipt*>(context);
        NOVA_REQUIRE(request == receipt.token && !receipt.settlements && receipt.store);
        NOVA_REQUIRE(status == (receipt.deliveries ? Status::Ok : Status::Cancelled));
        receipt.settled = status;
        ++receipt.settlements;
    }

    Listener Sink() noexcept {
        return {this, 17, version.runtime.generation, Alive, Deliver, Settle};
    }
};

struct Host {
    modules::ServiceSet services{};
    RuntimeToken token{};
    ServiceConfig resources{};
    world::ServiceConfig scene{};
    Images images{};
    world::TypeOps type{41, false, &images, Images::Prepare, Images::Fields, Images::Retire};
    sample::Files files{};
    MountInput input{};
    MountInfo info{};
    Receipt receipt{};
    uint32_t starts = 0;
    uint32_t cancels = 0;
    uint32_t cleanups = 0;
    bool failApp = false;

    // Observe both real services without changing their lifecycle results.
    static Status Source(void* context, RuntimeToken, Stage stage, bool& owns) noexcept {
        Host& host = *static_cast<Host*>(context);
        if (stage == Stage::Start) {
            owns = true;
        } else if (stage == Stage::Cleanup) {
            NOVA_REQUIRE(!host.resources.store && !host.scene.store && !host.files.refs);
            NOVA_REQUIRE(host.files.retains == host.files.releases);
        }
        host.Record(kFiles, stage);
        return Status::Ok;
    }

    static Status Resources(void* context, RuntimeToken token, Stage stage, bool& owns) noexcept {
        Host& host = *static_cast<Host*>(context);
        host.Record(kResources, stage);
        if (stage == Stage::Cleanup) {
            NOVA_REQUIRE(!host.scene.store && host.resources.store);
        }
        return ResourceService(&host.resources, token, stage, owns);
    }

    static Status Worlds(void* context, RuntimeToken token, Stage stage, bool& owns) noexcept {
        Host& host = *static_cast<Host*>(context);
        host.Record(kWorld, stage);
        NOVA_REQUIRE(host.resources.store);
        return world::WorldService(&host.scene, token, stage, owns);
    }

    static Status Application(void* context, RuntimeToken, Stage stage, bool& owns) noexcept {
        Host& host = *static_cast<Host*>(context);
        host.Record(kApp, stage);
        NOVA_REQUIRE(host.scene.store && host.resources.store);
        if (stage == Stage::Start) {
            owns = true;
            if (host.failApp) {
                NOVA_REQUIRE(Mount(*host.resources.store, host.input, host.info).status == Status::Ok);
                return Status::Failed;
            }
        } else if (stage == Stage::Cancel && host.receipt.token.serial) {
            NOVA_REQUIRE(host.receipt.settlements == 1);
        }
        return Status::Ok;
    }

    void Record(uint32_t id, Stage stage) noexcept {
        if (stage == Stage::Start) {
            starts = 10 * starts + id;
        } else if (stage == Stage::Cancel) {
            cancels = 10 * cancels + id;
        } else if (stage == Stage::Cleanup) {
            cleanups = 10 * cleanups + id;
        }
    }

    void Create() noexcept {
        resources.limits.readers = 16;
        resources.supports = sample::Supports;
        scene.resources = WorldResources(resources);
        scene.types = &type;
        scene.typeCount = 1;
        const modules::Service list[] = {{kApp, &kWorld, 1, this, Application},
                                         {kWorld, &kResources, 1, this, Worlds},
                                         {kResources, &kFiles, 1, this, Resources},
                                         {kFiles, nullptr, 0, this, Source}};
        modules::ServicePath path{};
        token = {};
        starts = 0;
        cancels = 0;
        cleanups = 0;
        NOVA_REQUIRE(services.Create(list, 4, path, token) == Status::Ok);
    }

    void StartReady() noexcept {
        Create();
        NOVA_REQUIRE(Start(token) == Status::Ok && starts == 1234);
        NOVA_REQUIRE(services.Query(token, kResources) == Status::Ok && resources.store && scene.store);
        info = {};
        NOVA_REQUIRE(Mount(*resources.store, input, info).status == Status::Ok);
        NOVA_REQUIRE(info.version.runtime == token && info.version.mount && !info.version.device);
        NOVA_REQUIRE(info.startup == 2 && info.onDemand == 65 && files.refs == 1);
        receipt = {};
        receipt.store = resources.store;
        receipt.version = info.version;
    }

    void Finish(uint32_t expectedCancel = 4321, uint32_t expectedCleanup = 4321) noexcept {
        NOVA_REQUIRE(Pump(token) == Status::Ok);
        RuntimeInfo state{};
        NOVA_REQUIRE(QueryRuntime(token, state) == Status::Ok && state.state == RuntimeState::Stopped);
        NOVA_REQUIRE(state.cleanupError == Status::Ok && !resources.store && !scene.store);
        NOVA_REQUIRE(RequestStop(token) == Status::Ok && Pump(token) == Status::Ok);
        NOVA_REQUIRE(cancels == expectedCancel && cleanups == expectedCleanup && !files.refs);
        NOVA_REQUIRE(images.prepared == images.retired && files.retains == files.releases);
        NOVA_REQUIRE(nova::Release(token) == Status::Ok && nova::Release(token) == Status::Stale);
    }

    void ExpectWait(uint64_t waiting) noexcept {
        NOVA_REQUIRE(RequestStop(token) == Status::Ok && Pump(token) == Status::Pending);
        NOVA_REQUIRE(nova::Release(token) == Status::Pending);
        modules::ServiceReport report{};
        NOVA_REQUIRE(services.Inspect(token, report) == Status::Ok && report.waiting == waiting);
        NOVA_REQUIRE(!report.firstFailure && !report.cleanupFailure && !cleanups && cancels == 4321);
        modules::ServiceOwner owners[4]{};
        uint32_t count = 0;
        NOVA_REQUIRE(services.InspectOwners(token, owners, 4, count) == Status::Ok && count == 4);
        for (uint32_t i = 0; i < count; ++i) {
            NOVA_REQUIRE(owners[i].id == i + 1 && owners[i].owns);
            NOVA_REQUIRE(owners[i].pendingDrain == (owners[i].id <= waiting));
        }
        NOVA_REQUIRE(resources.store && scene.store && files.refs == 1);
    }

    Ticket Issue() noexcept {
        Store& store = *resources.store;
        NOVA_REQUIRE(Request(store, kSample, receipt.Sink(), receipt.token).status == Status::Ok);
        Ticket ticket{};
        NOVA_REQUIRE(TakeWork(store, ticket).status == Status::Ok && ticket.runtime == token && ticket.serial);
        const Stats stats = Counters(store);
        NOVA_REQUIRE(stats.receipts == 1 && stats.work == 1 && stats.scratch == 80 && stats.reserved == 80);
        return ticket;
    }

    void Complete(Ticket ticket) noexcept {
        Store& store = *resources.store;
        NOVA_REQUIRE(RunWork(store, ticket).status == Status::Ok);
        uint32_t count = 0;
        NOVA_REQUIRE(PumpReads(store, 1, count).status == Status::Ok && count == 1);
        NOVA_REQUIRE(!receipt.deliveries && !receipt.settlements);
        FrameReport frame{};
        NOVA_REQUIRE(RunHeadlessFrame(token, {1}, {}, frame) == Status::Ok && frame.closed);
        NOVA_REQUIRE(receipt.deliveries == 1 && receipt.settlements == 1 && receipt.settled == Status::Ok);
        const Stats stats = Counters(store);
        NOVA_REQUIRE(!stats.receipts && !stats.work && !stats.scratch && !stats.reserved);
        NOVA_REQUIRE(files.Count(File::OnDemand).reads > 0);
    }
};

// A source can start another Runtime from its final release. The old Store must
// keep its configuration until that callback returns, including during cleanup.
struct ReleaseProbe {
    Host& host;
    void (*release)(void*) noexcept;
    modules::ServiceSet peer{};
    RuntimeToken token{};

    static void Invoke(void* context) noexcept {
        auto& files = *static_cast<sample::Files*>(context);
        auto& probe = *static_cast<ReleaseProbe*>(files.hookContext);
        ServiceConfig& config = probe.host.resources;
        const modules::Service service{kResources, nullptr, 0, &config, ResourceService};
        modules::ServicePath path{};
        NOVA_REQUIRE(probe.peer.Create(&service, 1, path, probe.token) == Status::Ok);
        const Status nested = Start(probe.token);
        printf("source release nested start=%u\n", static_cast<unsigned>(nested));
        NOVA_REQUIRE(nested == Status::Conflict && config.store && !probe.host.scene.store);
        Reclaimed retry{};
        NOVA_REQUIRE(Reclaim(*config.store, 1, retry).status == Status::Reentrant);
        probe.release(context);
    }
};

void FailStartup(Host& host) noexcept {
    host.Create();
    host.resources.limits.readers = 0;
    NOVA_REQUIRE(Start(host.token) == Status::Invalid && host.starts == 12 && !host.resources.store);
    host.Finish(21, 1);

    host.Create();
    host.failApp = true;
    NOVA_REQUIRE(Start(host.token) == Status::Failed && host.starts == 1234 && host.files.refs == 1);
    modules::ServiceReport report{};
    NOVA_REQUIRE(host.services.Inspect(host.token, report) == Status::Ok && report.firstFailure == kApp);
    NOVA_REQUIRE(host.services.Query(host.token, kResources) == Status::Failed);
    host.Finish();
    host.failApp = false;

    host.Create();
    NOVA_REQUIRE(Start(host.token) == Status::Ok);
    Store& store = *host.resources.store;
    MountInput wrong = host.input;
    ++wrong.abi;
    MountInfo info{};
    const Result failure = Mount(store, wrong, info);
    NOVA_REQUIRE(failure.status == Status::Incompatible && failure.fault == Fault::Version);
    NOVA_REQUIRE(failure.file == File::Delivery && !host.files.refs && Current(store, info).status != Status::Ok);
    NOVA_REQUIRE(!Counters(store).active && !Counters(store).reserved);
    MountInput guarded = host.input;
    NOVA_REQUIRE(guarded.source.context == &host.files && guarded.source.release);
    ReleaseProbe probe{host, guarded.source.release};
    host.files.hookContext = &probe;
    guarded.source.release = ReleaseProbe::Invoke;
    NOVA_REQUIRE(Mount(store, guarded, info).status == Status::Ok && host.files.refs == 1);
    NOVA_REQUIRE(RequestStop(host.token) == Status::Ok);
    host.Finish();
    host.files.hookContext = nullptr;
    NOVA_REQUIRE(probe.token.id && Pump(probe.token) == Status::Ok && nova::Release(probe.token) == Status::Ok);
    printf("startup rejected limits, partial app cleanup=%u, incompatible ABI then remounted\n", host.cleanups);
}

void RejectSharedConfig(Host& live) noexcept {
    modules::ServiceSet other{};
    modules::ServicePath path{};
    RuntimeToken token{};
    const modules::Service duplicate{kResources, nullptr, 0, &live.resources, ResourceService};
    Store* original = live.resources.store;
    NOVA_REQUIRE(other.Create(&duplicate, 1, path, token) == Status::Ok);
    NOVA_REQUIRE(Start(token) == Status::Conflict && Pump(token) == Status::Ok);
    NOVA_REQUIRE(nova::Release(token) == Status::Ok && live.resources.store == original);
    MountInfo current{};
    NOVA_REQUIRE(Current(*original, current).status == Status::Ok && current.version == live.info.version);
}

world::Snapshot MakeSnapshot(Host& host) noexcept {
    world::Store& store = *host.scene.store;
    world::WorldRef ref{};
    world::Edit edit{};
    world::Draft entity{};
    world::Draft component{};
    NOVA_REQUIRE(world::OpenWorld(store, ref).status == Status::Ok);
    NOVA_REQUIRE(world::Begin(store, ref, edit).status == Status::Ok);
    NOVA_REQUIRE(world::StageEntity(store, edit, {}, entity).status == Status::Ok);
    const world::Field texture{1, world::FieldKind::Texture, 0, kImage};
    const world::ComponentDesc desc{{{}, entity}, host.type.type, 1, &texture, 1};
    NOVA_REQUIRE(world::StageComponent(store, edit, desc, component).status == Status::Ok);
    world::Published published[2]{};
    uint32_t count = 0;
    NOVA_REQUIRE(world::Commit(store, edit, published, 2, count).status == Status::Ok && count == 2);
    world::Snapshot snapshot{};
    NOVA_REQUIRE(world::Capture(store, ref, snapshot).status == Status::Ok);
    return snapshot;
}

void CheckBridge(Host& owner, Host& peer, world::Snapshot snapshot) noexcept {
    world::SnapshotView image{};
    NOVA_REQUIRE(world::ReadSnapshot(*owner.scene.store, snapshot, image).status == Status::Ok);
    NOVA_REQUIRE(image.info.components == 1 && image.components[0].bindingCount == 1);
    world::Binding copy = image.components[0].bindings[0].binding;
    const world::Resources& local = owner.scene.resources;
    const world::Resources& foreign = peer.scene.resources;
    NOVA_REQUIRE(copy.key == kImage && copy.version.runtime == owner.token && !copy.version.device);
    const uint64_t serial = copy.lease;
    world::TextureView texture{};
    NOVA_REQUIRE(foreign.read(foreign.context, copy, texture) == Status::Stale);
    foreign.release(foreign.context, copy);
    NOVA_REQUIRE(serial && copy.lease == serial);
    NOVA_REQUIRE(local.read(local.context, copy, texture) == Status::Ok);
    NOVA_REQUIRE(texture.bytes == 16 && texture.rgba && texture.rgba[0] == 255 && texture.stride == 8);
    if (owner.cancels) {
        return;
    }
    world::Version wrong = copy.version;
    ++wrong.device;
    world::Binding rejected{};
    NOVA_REQUIRE(local.acquire(local.context, kImage, wrong, rejected) == Status::Stale && !rejected.lease);
}

void RejectNewReaders(Host& host, const Lease& reader) noexcept {
    Store& store = *host.resources.store;
    VerifyView(store, reader);
    Lease rejected{};
    NOVA_REQUIRE(Acquire(store, kBlade, reader.version, rejected).status == Status::Stale);
    NOVA_REQUIRE(Retain(store, reader, rejected).status == Status::Stale && !rejected.serial);
    RequestToken request{};
    NOVA_REQUIRE(Request(store, kSample, host.receipt.Sink(), request).status == Status::Stale);
    NOVA_REQUIRE(!request.serial);
}

// Each of the three holds must independently keep the source alive. Both
// runtimes deliberately use the same content identity and local serials.
void StopOne(Host& first, Host& peer) noexcept {
    Store& a = *first.resources.store;
    Store& b = *peer.resources.store;
    Lease direct{};
    Lease other{};
    NOVA_REQUIRE(Acquire(a, kBlade, first.info.version, direct).status == Status::Ok);
    NOVA_REQUIRE(Acquire(b, kBlade, peer.info.version, other).status == Status::Ok);
    const Lease stale = direct;
    NOVA_REQUIRE(stale.version.revision == other.version.revision && stale.version.runtime != other.version.runtime);
    NOVA_REQUIRE(Release(b, direct).status == Status::Stale && direct == stale);
    VerifyView(b, other);
    const world::Snapshot left = MakeSnapshot(first);
    const world::Snapshot right = MakeSnapshot(first);
    NOVA_REQUIRE(left.world != right.world && Counters(a).readers == 5);
    CheckBridge(first, peer, right);
    const Ticket issued = first.Issue();
    const Ticket concurrent = peer.Issue();
    NOVA_REQUIRE(Cancel(b, first.receipt.token).status == Status::Stale);
    NOVA_REQUIRE(RunWork(b, issued).status == Status::Stale);
    NOVA_REQUIRE(!first.files.Count(File::OnDemand).sizes && !peer.files.Count(File::OnDemand).sizes);
    first.ExpectWait(kWorld);
    NOVA_REQUIRE(first.receipt.settled == Status::Cancelled && first.receipt.settlements == 1 &&
                 !first.receipt.deliveries);
    NOVA_REQUIRE(first.images.retired == 2 && Counters(a).readers == 3);
    CheckBridge(first, peer, right);
    RejectNewReaders(first, direct);
    NOVA_REQUIRE(world::ReleaseSnapshot(*first.scene.store, left).status == Status::Ok);
    first.ExpectWait(kWorld);
    NOVA_REQUIRE(Counters(a).readers == 2);
    NOVA_REQUIRE(world::ReleaseSnapshot(*first.scene.store, right).status == Status::Ok);
    first.ExpectWait(kResources);
    NOVA_REQUIRE(Counters(a).readers == 1);
    NOVA_REQUIRE(Release(a, direct).status == Status::Ok && direct == Lease{});
    first.ExpectWait(kResources);
    const Stats pending = Counters(a);
    NOVA_REQUIRE(!pending.readers && !pending.receipts && pending.work == 1 && pending.reserved == 80);
    peer.Complete(concurrent);
    VerifyView(b, other);
    NOVA_REQUIRE(RunWork(a, issued).status == Status::Ok);
    first.Finish();
    NOVA_REQUIRE(!first.files.Count(File::OnDemand).reads && first.receipt.settlements == 1);

    NOVA_REQUIRE(RequestStop(peer.token) == Status::Ok);
    peer.ExpectWait(kResources);
    VerifyView(b, other);
    NOVA_REQUIRE(Counters(b).readers == 1 && !Counters(b).work);
    NOVA_REQUIRE(Release(b, other).status == Status::Ok);
    peer.Finish();

    first.StartReady();
    Store& fresh = *first.resources.store;
    NOVA_REQUIRE(first.token != issued.runtime && RunWork(fresh, issued).status == Status::Stale);
    View expired{};
    NOVA_REQUIRE(Read(fresh, stale, expired).status == Status::Stale);
    first.Complete(first.Issue());
    NOVA_REQUIRE(RequestStop(first.token) == Status::Ok);
    first.Finish();
    printf("worlds=2 snapshots=2 readers=5/3/2/1/0 cancelled=1 lateRead=0 peer=ok recovery=ok cleanup=%u\n",
           first.cleanups);
}

// RunWork is deliberately called synchronously by the owner. The source
// reenters the host while the last subscriber's file read is in progress.
void StopWhileReading(void* context, File file, uint64_t job, uint64_t, uint32_t) noexcept {
    if (file != File::OnDemand) {
        return;
    }
    Host& host = *static_cast<Host*>(context);
    if (host.receipt.settlements) {
        return;
    }
    NOVA_REQUIRE(job);
    host.ExpectWait(kResources);
    NOVA_REQUIRE(host.files.cancelledJob == job && host.receipt.settlements == 1);
    NOVA_REQUIRE(host.receipt.settled == Status::Cancelled && !host.receipt.deliveries);
}

void StopRunning(Host& host, bool liveWorld) noexcept {
    host.StartReady();
    if (liveWorld) {
        // Leave the live World as the sole reader. During synchronous RunWork,
        // WorldService returns this lease inside a still-active source callback.
        const world::Snapshot snapshot = MakeSnapshot(host);
        NOVA_REQUIRE(world::ReleaseSnapshot(*host.scene.store, snapshot).status == Status::Ok);
    }
    const uint32_t readers = liveWorld ? 1u : 0u;
    NOVA_REQUIRE(Counters(*host.resources.store).readers == readers);
    const uint32_t cancellations = host.files.cancels;
    const Ticket ticket = host.Issue();
    host.files.hookContext = &host;
    host.files.beforeRead = StopWhileReading;
    NOVA_REQUIRE(RunWork(*host.resources.store, ticket).status == Status::Ok);
    host.files.beforeRead = nullptr;
    NOVA_REQUIRE(host.receipt.settled == Status::Cancelled && host.files.cancels == cancellations + 1);
    const Stats pending = Counters(*host.resources.store);
    printf("nested stop live=%u retired=%u readers=%u work=%u receipts=%u\n", readers, host.images.retired,
           pending.readers, pending.work, pending.receipts);
    NOVA_REQUIRE(host.images.retired == readers && !pending.readers && !pending.receipts && pending.work == 1);
    host.Finish();
    NOVA_REQUIRE(host.receipt.settlements == 1 && !host.receipt.deliveries);
    host.StartReady();
    host.Complete(host.Issue());
    NOVA_REQUIRE(RequestStop(host.token) == Status::Ok);
    host.Finish();
    printf("inflight=cancelled callbacks=0 settlements=1 sourceCancels=1 retry=ok\n");
}

int Exercise(int argc, char** argv) noexcept {
    Host first{};
    Host peer{};
    NOVA_REQUIRE(argc == 7 && sample::Parse(argv + 1, first.files, first.input));
    NOVA_REQUIRE(sample::Parse(argv + 1, peer.files, peer.input));
    FailStartup(first);
    first.StartReady();
    RejectSharedConfig(first);
    peer.StartReady();
    StopOne(first, peer);
    StopRunning(peer, false);
    StopRunning(peer, true);
    printf("lifecycle=ok\n");
    return 0;
}

} // namespace
} // namespace nova::resources

int main(int argc, char** argv) {
    return nova::resources::Exercise(argc, argv);
}
