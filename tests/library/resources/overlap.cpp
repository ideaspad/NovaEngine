// TEST-010-10. Real package overlap, policy migration and detached CPU readers.
#include "project/io.hpp"

#include <nova/resources_change.hpp>
#include <stdio.h>

namespace {
using namespace nova::resources;
using nova::FrameToken;
using nova::RequestToken;
using nova::Status;

constexpr Key kBlade{0xc300000000000012ULL, 7, 1, Kind::Texture};
constexpr Key kMain{0xc300000000000021ULL, 0, 0, Kind::Prefab};
constexpr Key kPreview{0xc300000000000022ULL, 0, 0, Kind::Prefab};
constexpr Key kHigh{0xd800000000000040ULL, 0, 0, Kind::Texture};
constexpr Key kOrdinary{0xd800000000000001ULL, 0, 0, Kind::Texture};
constexpr uint64_t kStart = 80 + 104; // Blade and main. Pack headers do not reside in the store.

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "overlap failed at line %d: %s\n", __LINE__, #__VA_ARGS__);                                \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) CHECK(Success((__VA_ARGS__)))

bool Success(Status status) {
    if (status != Status::Ok) {
        fprintf(stderr, "status=%u\n", static_cast<unsigned>(status));
        return false;
    }
    return true;
}

bool Success(Result result) {
    if (result.status != Status::Ok || result.fault != Fault::None) {
        fprintf(stderr, "status=%u fault=%u file=%u guid=%016llx shortage=%llu\n", static_cast<unsigned>(result.status),
                static_cast<unsigned>(result.fault), static_cast<unsigned>(result.file),
                static_cast<unsigned long long>(result.guid), static_cast<unsigned long long>(result.shortage));
        return false;
    }
    return true;
}

struct Delivery {
    sample::Files files;
    MountInput input{};

    bool Balanced() const {
        return !files.refs.load() && files.retains.load() == files.releases.load();
    }
};

struct Receipt {
    RequestToken token{};
    Notice notice{};
    uint32_t delivered = 0;
    uint32_t settled = 0;
    Status status = Status::Pending;

    static bool Alive(void*, uint64_t owner, uint64_t generation) noexcept {
        return owner == 1 && generation == 1;
    }
    static Status Deliver(void* context, RequestToken token, const Notice& notice) noexcept {
        auto& receipt = *static_cast<Receipt*>(context);
        if (token != receipt.token || receipt.settled) {
            return Status::Failed;
        }
        ++receipt.delivered;
        receipt.notice = notice;
        return Status::Ok;
    }
    static void Settle(void* context, RequestToken token, Status status) noexcept {
        auto& receipt = *static_cast<Receipt*>(context);
        ++receipt.settled;
        receipt.status = token == receipt.token ? status : Status::Failed;
    }
};

bool Pixel(Store& store, const Lease& lease, bool green) {
    View view{};
    OK(Read(store, lease, view));
    CHECK(view.data && view.bytes == 80 && view.pixels && view.width == 2 && view.height == 2);
    CHECK(!view.x && !view.y && view.sliceWidth == 1 && view.sliceHeight == 1);
    CHECK(view.pixels[0] == (green ? 0 : 255) && view.pixels[1] == (green ? 255 : 0));
    CHECK(!view.pixels[2] && view.pixels[3] == 255);
    return true;
}

bool Resident(Store& store, const Key& key, bool expected) {
    Description description{};
    OK(Describe(store, key, description));
    CHECK(description.resident == expected);
    return true;
}

bool Counts(Store& store, uint64_t active, uint64_t retired, uint64_t reserved, uint64_t fixed) {
    Stats stats{};
    OK(Inspect(store, stats));
    if (stats.active != active || stats.retired != retired || stats.reserved != reserved || stats.fixed != fixed) {
        fprintf(stderr, "active=%llu retired=%llu reserved=%llu fixed=%llu expected=%llu,%llu,%llu,%llu\n",
                static_cast<unsigned long long>(stats.active), static_cast<unsigned long long>(stats.retired),
                static_cast<unsigned long long>(stats.reserved), static_cast<unsigned long long>(stats.fixed),
                static_cast<unsigned long long>(active), static_cast<unsigned long long>(retired),
                static_cast<unsigned long long>(reserved), static_cast<unsigned long long>(fixed));
        return false;
    }
    CHECK(!stats.work && !stats.receipts && !stats.scratch);
    return true;
}

struct Host {
    bool owns = false;
    nova::RuntimeToken runtime{};
    ServiceConfig config{};
    MountInfo current{};
    uint64_t frame = 0;

    static Status Lifecycle(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
        auto& host = *static_cast<Host*>(context);
        return ResourceService(&host.config, token, stage, host.owns);
    }

    bool Start(Delivery& first, uint64_t capacity, uint64_t fixed = 104) {
        config.limits = {capacity, capacity, fixed, 16, 2, 4};
        config.supports = sample::Supports;
        const nova::RuntimeConfig options{this, Lifecycle};
        OK(nova::CreateRuntime(nova::kRuntimeVersion, sizeof(options), &options, runtime));
        OK(nova::Start(runtime));
        CHECK(owns && config.store);
        OK(Mount(*config.store, first.input, current));
        OK(EnableChanges(*config.store, 1));
        CHECK(current.entries == 67 && current.startup == 2 && current.onDemand == 65);
        CHECK(!first.files.Count(File::OnDemand).sizes && first.files.refs.load() == 1);
        CHECK(Counts(*config.store, kStart, 0, 0, 0));
        return true;
    }

    bool Stop() {
        Stats stats{};
        OK(Inspect(*config.store, stats));
        CHECK(!stats.retired && !stats.readers && !stats.fixed && !stats.reserved);
        OK(nova::RequestStop(runtime));
        OK(nova::Pump(runtime));
        nova::RuntimeInfo state{};
        OK(nova::QueryRuntime(runtime, state));
        CHECK(state.state == nova::RuntimeState::Stopped && !config.store && !owns);
        CHECK(state.firstError == Status::Ok && state.cleanupError == Status::Ok);
        OK(nova::Release(runtime));
        return true;
    }

    bool OpenFrame() {
        nova::FrameReport report{};
        OK(nova::RunHeadlessFrame(runtime, {++frame}, {}, report));
        CHECK(report.closed && !report.entered && !report.submitted && report.token == FrameToken{runtime, frame});
        OK(FrameMount(*config.store, report.token, current));
        MountInfo observed{};
        OK(Current(*config.store, observed));
        CHECK(current.version == observed.version);
        return true;
    }

    bool Load(const Key& key) {
        Receipt receipt{};
        const Listener listener{&receipt, 1, 1, Receipt::Alive, Receipt::Deliver, Receipt::Settle};
        OK(Request(*config.store, key, listener, receipt.token));
        Ticket ticket{};
        OK(TakeWork(*config.store, ticket));
        OK(RunWork(*config.store, ticket));
        // Begin has already taken its mailbox snapshot when maintenance posts this completion.
        CHECK(OpenFrame());
        CHECK(!receipt.delivered && !receipt.settled && receipt.status == Status::Pending);
        CHECK(Resident(*config.store, key, true));
        CHECK(OpenFrame());
        CHECK(receipt.status == Status::Ok && receipt.delivered == 1 && receipt.settled == 1);
        CHECK(receipt.notice.version == current.version && receipt.notice.key == key);
        OK(receipt.notice.result);
        return true;
    }

    bool Prepare(Delivery& next, Revision& revision, Fault expected = Fault::None, uint64_t shortage = 0) {
        auto& store = *config.store;
        const uint32_t refs = next.files.refs.load();
        Change ticket{};
        OK(QueueChange(store, current.version, next.input, ticket));
        CHECK(ticket.serial && ticket.base == current.version.mount && next.files.refs.load() == refs + 1);
        OK(InspectChange(store, ticket, revision));
        CHECK(revision.phase == Phase::Directory);
        for (uint32_t step = 0; step < 8 && revision.phase != Phase::Ready && revision.phase != Phase::Rejected;
             ++step) {
            const Status pumped = nova::Pump(runtime);
            OK(InspectChange(store, ticket, revision));
            CHECK(pumped == Status::Ok || pumped == Status::Pending);
        }
        CHECK(revision.ticket == ticket && revision.before == current.version);
        CHECK(revision.after == Version{} && revision.effective == FrameToken{});
        MountInfo observed{};
        OK(Current(store, observed));
        CHECK(observed.version == current.version);
        if (expected != Fault::None) {
            const auto& result = revision.result;
            printf("refused=%llu status=%u fault=%u phase=%u\n", static_cast<unsigned long long>(result.shortage),
                   static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
                   static_cast<unsigned>(revision.phase));
            CHECK(revision.phase == Phase::Rejected && result.fault == expected && result.shortage == shortage);
            if (expected == Fault::PayloadBudget || expected == Fault::FixedBudget) {
                CHECK(result.status == Status::Capacity);
            } else {
                CHECK(result.status == Status::Invalid && result.file == File::Catalog && result.guid == kHigh.guid);
            }
            CHECK(next.files.refs.load() == refs);
        } else {
            CHECK(revision.phase == Phase::Ready && next.files.refs.load() == refs + 1);
            OK(revision.result);
        }
        return true;
    }

    bool Publish(const Revision& ready) {
        CHECK(OpenFrame());
        Revision committed{};
        OK(InspectChange(*config.store, ready.ticket, committed));
        OK(committed.result);
        CHECK(committed.phase == Phase::Published && committed.effective == FrameToken{runtime, frame});
        CHECK(committed.before == ready.before && committed.after == current.version);
        CHECK(current.version.mount == ready.before.mount + 1 && current.version.revision != ready.before.revision);
        CHECK(committed.payload == ready.payload);
        // Source release is an owner-side maintenance operation, never a publication callback.
        OK(nova::Pump(runtime));
        return true;
    }
};

// Neither old block is held. Preparation must still preserve both on failure.
bool OneByteShort(Delivery& a, Delivery& b) {
    Host host;
    CHECK(host.Start(a, 2 * kStart - 1));
    auto& store = *host.config.store;
    const Version baseline = host.current.version;
    Revision rejected{};
    CHECK(host.Prepare(b, rejected, Fault::PayloadBudget, 1));
    CHECK(rejected.result.guid == kBlade.guid && rejected.result.file == File::Startup);
    CHECK(rejected.result.offset == 80);
    CHECK(Counts(store, kStart, 0, 0, 0) && Resident(store, kBlade, true) && Resident(store, kMain, true));
    CHECK(b.Balanced() && !b.files.Count(File::Startup).reads);
    Stats stats{};
    OK(Inspect(store, stats));
    CHECK(!stats.evicted && stats.peak == kStart);
    CHECK(host.OpenFrame() && host.current.version == baseline);
    // A real lease or policy pin must outrank the first rollback-only block.
    Lease reader{};
    OK(Acquire(store, kMain, baseline, reader));
    CHECK(host.Prepare(b, rejected, Fault::PayloadBudget, 1));
    CHECK(rejected.result.guid == kMain.guid && rejected.result.file == File::Startup);
    OK(Release(store, reader));
    OK(Prioritize(store, kMain, Priority::Fixed));
    CHECK(host.Prepare(b, rejected, Fault::PayloadBudget, 1));
    CHECK(rejected.result.guid == kMain.guid && rejected.result.file == File::Startup);
    OK(Prioritize(store, kMain, Priority::Normal));
    // Queued scratch is a commitment even without a resident reader.
    Receipt waiting{};
    OK(Request(store, kOrdinary, {&waiting, 1, 1, Receipt::Alive, Receipt::Deliver, Receipt::Settle}, waiting.token));
    CHECK(host.Prepare(b, rejected, Fault::PayloadBudget, 81));
    CHECK(rejected.result.guid == kOrdinary.guid && rejected.result.file == File::OnDemand);
    OK(Cancel(store, waiting.token));
    CHECK(waiting.settled == 1 && waiting.status == Status::Cancelled && !waiting.delivered);
    CHECK(Counts(store, kStart, 0, 0, 0));
    // The owner can explicitly make room and submit a fresh operation.
    Reclaimed freed{};
    OK(Reclaim(store, 1, freed));
    CHECK(freed.bytes == 80 || freed.bytes == 104);
    Revision ready{};
    CHECK(host.Prepare(b, ready));
    CHECK(ready.payload == kStart && ready.ticket.serial != rejected.ticket.serial);
    CHECK(Counts(store, kStart - freed.bytes, 0, kStart, 0));
    CHECK(host.Publish(ready));
    CHECK(a.Balanced() && !b.files.Count(File::OnDemand).reads);
    CHECK(Counts(store, kStart, 0, 0, 0));
    CHECK(host.Stop() && b.Balanced());
    return true;
}

// The second slice increases the same fixed texture from 80 to 104 bytes.
bool FixedGrowth(Delivery& a, Delivery& multi) {
    Host host;
    CHECK(host.Start(a, 2 * kStart + 24, 80));
    auto& store = *host.config.store;
    OK(Prioritize(store, kBlade, Priority::Fixed));
    Revision refused{};
    CHECK(host.Prepare(multi, refused, Fault::FixedBudget, 24));
    CHECK(refused.result.guid == kBlade.guid && refused.result.file == File::Startup && refused.result.offset == 80);
    CHECK(multi.Balanced() && !multi.files.Count(File::Startup).reads && Counts(store, kStart, 0, 0, 80));
    OK(Prioritize(store, kBlade, Priority::Normal));
    Revision ready{};
    CHECK(host.Prepare(multi, ready) && ready.payload == kStart + 24);
    CHECK(host.Publish(ready) && Counts(store, kStart + 24, 0, 0, 0));
    CHECK(host.Stop() && multi.Balanced());
    return true;
}

// An independent red reader survives A -> B. Its bytes must count against B -> A.
bool RetiredPressure(Delivery& a, Delivery& b) {
    Host host;
    CHECK(host.Start(a, 2 * kStart));
    auto& store = *host.config.store;
    const Version first = host.current.version;
    Lease red{};
    OK(Acquire(store, kBlade, first, red));
    Revision ready{};
    CHECK(host.Prepare(b, ready));
    CHECK(Counts(store, kStart, 0, kStart, 0) && Pixel(store, red, false));
    CHECK(host.Publish(ready));
    CHECK(Counts(store, kStart, 80, 0, 0) && Pixel(store, red, false));
    CHECK(Check(store, red, host.current.version).status == Status::Stale);
    Lease green{};
    OK(Acquire(store, kBlade, host.current.version, green));
    CHECK(Pixel(store, green, true));
    Revision refused{};
    CHECK(host.Prepare(a, refused, Fault::PayloadBudget, 80));
    CHECK(refused.result.guid == red.key.guid && refused.result.file == File::Startup && refused.result.offset == 80);
    CHECK(Counts(store, kStart, 80, 0, 0) && a.files.refs.load() == 1 && b.files.refs.load() == 1);
    CHECK(Pixel(store, red, false) && Pixel(store, green, true));
    OK(Release(store, red));
    OK(nova::Pump(host.runtime));
    CHECK(Counts(store, kStart, 0, 0, 0) && a.Balanced());
    CHECK(host.Prepare(a, ready) && ready.ticket.serial != refused.ticket.serial);
    CHECK(host.Publish(ready));
    CHECK(host.current.version.revision == first.revision && host.current.version.mount > first.mount);
    CHECK(Pixel(store, green, true) && Counts(store, kStart, 80, 0, 0));
    OK(Release(store, green));
    OK(nova::Pump(host.runtime));
    Stats stats{};
    OK(Inspect(store, stats));
    CHECK(!stats.retired && !stats.reserved && stats.peak == 2 * kStart && b.Balanced());
    printf("retired=80 retryPeak=%llu generation=%llu\n", static_cast<unsigned long long>(stats.peak),
           static_cast<unsigned long long>(host.current.version.mount));
    CHECK(host.Stop() && a.Balanced());
    return true;
}

bool Policies(Delivery& a, Delivery& b, Delivery& demand) {
    // A has all five blocks. B inherits the fixed preview and the high-priority
    // texture, but not the ordinary sample, even with an independent old reader.
    constexpr uint64_t bBytes = kStart + 104 + 80;
    constexpr uint64_t aBytes = bBytes + 80;
    constexpr uint64_t capacity = aBytes + bBytes;
    Host host;
    CHECK(host.Start(a, capacity));
    auto& store = *host.config.store;
    CHECK(host.Load(kPreview) && host.Load(kHigh) && host.Load(kOrdinary));
    OK(Prioritize(store, kPreview, Priority::Fixed));
    OK(Prioritize(store, kHigh, Priority::High));
    Batch batch{};
    OK(Track(store, {kBlade, {}}, batch));
    Lease red{}, copy{}, ordinary{};
    OK(AcquireBatch(store, batch, red));
    OK(Retain(store, red, copy));
    OK(Acquire(store, kOrdinary, host.current.version, ordinary));
    CHECK(Counts(store, aBytes, 0, 0, 104));
    Revision ready{};
    CHECK(host.Prepare(b, ready));
    CHECK(ready.payload == bBytes && ready.bindings == 1 && !ready.placeholders);
    CHECK(Counts(store, aBytes, 0, bBytes, 104));
    const Change cancelled = ready.ticket;
    OK(CancelChange(store, cancelled));
    Revision discarded{};
    OK(InspectChange(store, cancelled, discarded));
    CHECK(discarded.phase == Phase::Cancelled && b.Balanced());
    CHECK(Counts(store, aBytes, 0, 0, 104) && Pixel(store, red, false));
    CHECK(host.Prepare(b, ready) && ready.ticket.serial != cancelled.serial);
    CHECK(Counts(store, aBytes, 0, bBytes, 104));
    CHECK(host.Publish(ready));
    CHECK(Counts(store, bBytes, 160, 0, 104));
    CHECK(Resident(store, kOrdinary, false) && Resident(store, kPreview, true) && Resident(store, kHigh, true));
    CHECK(Pixel(store, red, false) && Pixel(store, copy, false));
    Lease green{};
    OK(AcquireBatch(store, batch, green));
    CHECK(green.version == host.current.version && Pixel(store, green, true));
    OK(Untrack(store, batch));
    // Make the normal main block newer than the high-priority texture.
    Lease recent{};
    OK(Acquire(store, kMain, host.current.version, recent));
    OK(Release(store, recent));
    Reclaimed freed{};
    OK(Reclaim(store, 1, freed));
    CHECK(freed.bytes == 104 && Resident(store, kMain, false) && Resident(store, kHigh, true));

    // onlyDemand lacks sample 64. Fixed must reject its removal without mutating B.
    OK(Prioritize(store, kPreview, Priority::Normal));
    OK(Prioritize(store, kHigh, Priority::Fixed));
    Revision missing{};
    CHECK(host.Prepare(demand, missing, Fault::Key));
    CHECK(demand.Balanced() && !demand.files.Count(File::OnDemand).reads);
    CHECK(Counts(store, bBytes - 104, 160, 0, 80) && Pixel(store, green, true));
    CHECK(host.OpenFrame() && host.current.version == green.version);
    OK(Prioritize(store, kHigh, Priority::High));
    OK(Prioritize(store, kPreview, Priority::Fixed));
    // onlyDemand has no startup roots. The fixed preview alone pulls in blade.
    // The missing high-priority sample is optional, main is unreferenced.
    CHECK(host.Prepare(demand, ready));
    CHECK(ready.payload == 104 + 80 && !ready.bindings && !ready.placeholders);
    CHECK(Counts(store, bBytes - 104, 160, 184, 104));
    CHECK(host.Publish(ready));
    CHECK(host.current.startup == 0 && host.current.onDemand == 3);
    CHECK(Counts(store, 184, 240, 0, 104));
    CHECK(Resident(store, kBlade, true) && Resident(store, kPreview, true) && Resident(store, kMain, false));
    Key dependency{};
    OK(Dependency(store, kPreview, 0, dependency));
    CHECK(dependency.guid == kBlade.guid && dependency.type == Kind::Texture && !dependency.hasLocalId);
    CHECK(demand.files.Count(File::OnDemand).bytes >= 368);
    Lease current{};
    OK(Acquire(store, kBlade, host.current.version, current));
    CHECK(Pixel(store, current, false) && Pixel(store, green, true) && Pixel(store, red, false));
    CHECK(a.files.refs.load() == 1 && b.files.refs.load() == 1 && demand.files.refs.load() == 1);
    // Return the middle generation first, then release two readers of one old block.
    OK(Release(store, green));
    OK(nova::Pump(host.runtime));
    CHECK(b.Balanced() && Counts(store, 184, 160, 0, 104));
    OK(Release(store, ordinary));
    OK(Release(store, red));
    OK(nova::Pump(host.runtime));
    CHECK(a.files.refs.load() == 1 && Counts(store, 184, 80, 0, 104) && Pixel(store, copy, false));
    OK(Release(store, copy));
    OK(nova::Pump(host.runtime));
    CHECK(a.Balanced() && Counts(store, 184, 0, 0, 104));
    OK(Release(store, current));
    OK(Prioritize(store, kPreview, Priority::Normal));
    OK(Reclaim(store, 184, freed));
    CHECK(freed.bytes == 184 && Counts(store, 0, 0, 0, 0));
    Stats stats{};
    OK(Inspect(store, stats));
    CHECK(stats.peak == capacity);
    CHECK(host.Stop() && demand.Balanced());
    printf("overlapPeak=%llu closure=%llu sources=%u,%u,%u\n", static_cast<unsigned long long>(stats.peak),
           static_cast<unsigned long long>(ready.payload), a.files.refs.load(), b.files.refs.load(),
           demand.files.refs.load());
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 19 && argc != 25) {
        fprintf(stderr, "overlap requires 65, 65B, onlyDemand and optionally multi deliveries\n");
        return 2;
    }
    Delivery a, b, demand, multi;
    if (!sample::Parse(argv + 1, a.files, a.input) || !sample::Parse(argv + 7, b.files, b.input) ||
        !sample::Parse(argv + 13, demand.files, demand.input) ||
        (argc == 25 && !sample::Parse(argv + 19, multi.files, multi.input))) {
        fprintf(stderr, "overlap invalid delivery arguments\n");
        return 2;
    }
    if (!OneByteShort(a, b) || !RetiredPressure(a, b) || (argc == 25 && !FixedGrowth(a, multi)) ||
        !Policies(a, b, demand)) {
        return 1;
    }
    puts("overlap=ok");
    return 0;
}
