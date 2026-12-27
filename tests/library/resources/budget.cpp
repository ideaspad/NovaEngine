// TEST-010-10. An installed SDK consumer with real NBL1 blocks and independent readers.
#include "project/io.hpp"

#include <nova/services.hpp>
#include <stdio.h>

namespace {
using namespace nova::resources;
using nova::RequestToken;
using nova::Status;

// The "multi" fixture has 2 startup blocks, 65 more textures and one preview.
// Budget the imported blocks, excluding both 80-byte pack headers.
constexpr Key kBlade{0xc300000000000012ULL, 0, 0, Kind::Texture};
constexpr Key kTip{kBlade.guid, 7, 1, Kind::Texture};
constexpr Key kEdge{kBlade.guid, 8, 1, Kind::Texture};
constexpr Key kMain{0xc300000000000021ULL, 0, 0, Kind::Prefab};
constexpr Key kPreview{0xc300000000000022ULL, 0, 0, Kind::Prefab};
constexpr uint64_t kStartup = 104 + 104;
constexpr uint64_t kTotal = kStartup + 65 * 80 + 104;

constexpr Key Sample(uint32_t number) {
    return {0xd800000000000000ULL + number, 0, 0, Kind::Texture};
}

#define CHECK(...)                                                                                                     \
    do {                                                                                                               \
        if (!(__VA_ARGS__)) {                                                                                          \
            fprintf(stderr, "budget failure at line %d: %s\n", __LINE__, #__VA_ARGS__);                                \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)
#define OK(...) CHECK(Matches((__VA_ARGS__), Status::Ok))

bool Matches(Status actual, Status expected) {
    if (actual != expected) {
        fprintf(stderr, "status=%u expected=%u\n", static_cast<unsigned>(actual), static_cast<unsigned>(expected));
        return false;
    }
    return true;
}

bool Matches(Result result, Status status, Fault fault = Fault::None) {
    const bool matched = result.status == status && result.fault == fault;
    if (!matched || status != Status::Ok) {
        fprintf(matched ? stdout : stderr, "status=%u fault=%u guid=%016llx shortage=%llu expected=%u/%u\n",
                static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
                static_cast<unsigned long long>(result.guid), static_cast<unsigned long long>(result.shortage),
                static_cast<unsigned>(status), static_cast<unsigned>(fault));
    }
    return matched;
}

bool Limited(Result result, Fault fault, uint64_t shortage) {
    CHECK(Matches(result, Status::Capacity, fault));
    CHECK(result.shortage == shortage);
    return true;
}

struct Receipt {
    RequestToken token{};
    Notice notice{};
    Status status = Status::Pending;
    uint32_t delivered = 0;
    uint32_t settled = 0;
    bool valid = true;

    Listener Sink() {
        return {this, 42, 9, Alive, Deliver, Settle};
    }

    static bool Alive(void*, uint64_t owner, uint64_t generation) noexcept {
        return owner == 42 && generation == 9;
    }

    static Status Deliver(void* context, RequestToken token, const Notice& notice) noexcept {
        auto& receipt = *static_cast<Receipt*>(context);
        ++receipt.delivered;
        receipt.valid = receipt.valid && !receipt.settled && token == receipt.token;
        receipt.notice = notice;
        return Status::Ok;
    }

    static void Settle(void* context, RequestToken token, Status status) noexcept {
        auto& receipt = *static_cast<Receipt*>(context);
        ++receipt.settled;
        receipt.valid = receipt.valid && token == receipt.token;
        receipt.status = status;
    }
};

struct Host {
    nova::modules::ServiceSet services;
    nova::RuntimeToken runtime{};
    ServiceConfig config{};
    MountInfo info{};
    uint64_t clock = 0;
    uint64_t calls = 0;

    bool Start(uint64_t capacity) {
        config.limits = {capacity, 104, 104, 2, 2, 4};
        config.supports = sample::Supports;
        const nova::modules::Service service{1, nullptr, 0, &config, ResourceService};
        nova::modules::ServicePath path{};
        OK(services.Create(&service, 1, path, runtime));
        OK(nova::Start(runtime));
        OK(services.Query(runtime, 1));
        CHECK(config.store);
        return true;
    }

    bool Stop() {
        OK(nova::RequestStop(runtime));
        OK(nova::Pump(runtime));
        nova::RuntimeInfo state{};
        OK(nova::QueryRuntime(runtime, state));
        CHECK(state.state == nova::RuntimeState::Stopped && !config.store);
        CHECK(state.firstError == Status::Ok && state.cleanupError == Status::Ok);
        OK(nova::Release(runtime));
        return true;
    }

    static Status Game(void* context, const nova::FrameView& frame) noexcept {
        auto& host = *static_cast<Host*>(context);
        ++host.calls;
        if (frame.token.runtime != host.runtime || frame.token.frameId != host.clock ||
            frame.monotonicNs != host.clock) {
            return Status::Failed;
        }
        return Status::Ok;
    }

    bool Frame() {
        nova::FrameReport report{};
        const uint64_t previous = calls;
        OK(nova::RunHeadlessFrame(runtime, {++clock}, {this, Game, nullptr}, report));
        CHECK(report.entered && report.closed && !report.submitted);
        CHECK(calls == previous + 1 && report.token.runtime == runtime && report.token.frameId == clock);
        return true;
    }

    bool Load(Key key, uint64_t bytes, bool protectNotice = false) {
        auto& store = *config.store;
        Receipt receipt{};
        OK(Request(store, key, receipt.Sink(), receipt.token));
        Stats before{};
        OK(Inspect(store, before));
        CHECK(before.reserved == bytes && before.scratch == bytes && before.work == 1 && before.receipts == 1);
        CHECK(before.active + bytes <= config.limits.payloadBytes && before.peak <= config.limits.payloadBytes);
        Ticket ticket{};
        OK(TakeWork(store, ticket));
        OK(RunWork(store, ticket));
        uint32_t processed = 0;
        OK(PumpReads(store, 1, processed));
        CHECK(processed == 1 && !receipt.delivered && !receipt.settled);
        Stats ready{};
        OK(Inspect(store, ready));
        CHECK(ready.active == before.active + bytes && !ready.reserved && !ready.scratch && !ready.work);
        CHECK(ready.receipts == 1 && ready.peak == before.peak);
        if (protectNotice) {
            Reclaimed blocked{};
            CHECK(Limited(Reclaim(store, bytes, blocked), Fault::Held, bytes));
            CHECK(!blocked.bytes && blocked.shortage == bytes && blocked.heldGuid == key.guid);
            CHECK(blocked.pending == 1 && !blocked.readers && !blocked.fixed);
        }
        CHECK(Frame());
        CHECK(receipt.valid && receipt.settled == 1 && receipt.delivered == 1 && receipt.status == Status::Ok);
        OK(receipt.notice.result);
        CHECK(receipt.notice.key == key && receipt.notice.version == info.version);
        CHECK(Receipt::Alive(nullptr, receipt.notice.owner, receipt.notice.generation));
        return true;
    }
};

bool Resident(Store& store, Key key, bool expected) {
    Description description{};
    OK(Describe(store, key, description));
    CHECK(description.resident == expected);
    return true;
}

bool SharedSlices(Host& host) {
    auto& store = *host.config.store;
    const Version version = host.info.version;
    Lease tip{}, edge{}, extra{};
    OK(Acquire(store, kTip, version, tip));
    OK(Acquire(store, kEdge, version, edge));
    CHECK(tip.serial && edge.serial && tip.serial != edge.serial);
    View a{}, b{};
    OK(Read(store, tip, a));
    OK(Read(store, edge, b));
    CHECK(a.data && a.data == b.data && a.bytes == 104 && b.bytes == 104);
    CHECK(a.pixels && a.pixels == b.pixels && a.width == 2 && a.height == 2);
    CHECK(!a.x && !a.y && b.x == 1 && !b.y);
    CHECK(a.sliceWidth == 1 && a.sliceHeight == 1 && b.sliceWidth == 1 && b.sliceHeight == 1);

    // Policy and bytes belong to the whole block, leases to individual readers.
    OK(Prioritize(store, kTip, Priority::Fixed));
    OK(Prioritize(store, kEdge, Priority::Fixed));
    CHECK(Limited(Prioritize(store, kMain, Priority::Fixed), Fault::FixedBudget, 104));
    CHECK(Limited(Retain(store, tip, extra), Fault::ReaderLimit, 1));
    CHECK(extra == Lease{});
    Stats stats{};
    OK(Inspect(store, stats));
    CHECK(stats.active == kStartup && stats.fixed == 104 && stats.readers == 2);
    OK(Prioritize(store, kBlade, Priority::Normal));
    Reclaimed partial{};
    CHECK(Limited(Reclaim(store, kStartup, partial), Fault::Held, 104));
    CHECK(partial.bytes == 104 && partial.shortage == 104 && partial.heldGuid == kBlade.guid);
    CHECK(partial.readers == 2 && !partial.pending && !partial.fixed && Resident(store, kMain, false));

    Lease forged = tip;
    forged.key = kEdge;
    CHECK(Matches(Release(store, forged), Status::Stale, Fault::Expired));
    Version other = version;
    ++other.mount;
    CHECK(Matches(Check(store, edge, other), Status::Stale, Fault::Version));
    const Lease stale = tip;
    OK(Release(store, tip));
    CHECK(tip == Lease{});
    OK(Retain(store, edge, extra));
    CHECK(extra.serial != edge.serial && extra.serial != stale.serial);
    CHECK(Matches(Check(store, stale, version), Status::Stale, Fault::Expired));
    View expired{};
    CHECK(Matches(Read(store, stale, expired), Status::Stale, Fault::Expired));
    CHECK(Matches(Retain(store, stale, tip), Status::Stale, Fault::Expired));
    OK(Release(store, edge));
    OK(Read(store, extra, b));
    CHECK(b.data == a.data && b.x == 1);
    OK(Release(store, extra));
    Reclaimed last{};
    OK(Reclaim(store, 1, last));
    CHECK(last.bytes == 104 && !last.shortage);
    OK(Inspect(store, stats));
    CHECK(!stats.active && !stats.fixed && !stats.readers && stats.evicted == kStartup);
    printf("slices=2 shared=104 partial=%llu held=%u\n", static_cast<unsigned long long>(partial.bytes),
           partial.readers);
    return true;
}

bool Pressure(Host& host) {
    auto& store = *host.config.store;
    Lease main{};
    OK(Prioritize(store, kBlade, Priority::Fixed));
    OK(Acquire(store, kMain, host.info.version, main));
    CHECK(host.Load(Sample(1), 80));
    // Only sample 1 (80) is reclaimable. Refuse a 104-byte reservation atomically.
    Receipt denied{};
    const Result refusal = Request(store, kPreview, denied.Sink(), denied.token);
    CHECK(Limited(refusal, Fault::PayloadBudget, 24));
    CHECK(refusal.guid == kMain.guid && refusal.file == File::OnDemand);
    CHECK(denied.token == RequestToken{} && !denied.delivered && !denied.settled);
    Stats stats{};
    OK(Inspect(store, stats));
    CHECK(stats.active == 288 && stats.peak == 288 && stats.fixed == 104 && !stats.evicted);
    CHECK(!stats.reserved && !stats.scratch && !stats.work && !stats.receipts);
    CHECK(Resident(store, Sample(1), true));
    OK(Check(store, main, host.info.version));
    OK(Release(store, main));
    CHECK(host.Load(kPreview, 104));
    CHECK(Resident(store, kMain, false) && Resident(store, Sample(1), true));
    OK(Inspect(store, stats));
    CHECK(stats.active == 288 && stats.peak == 288 && stats.evicted == 104);
    Reclaimed partial{};
    CHECK(Limited(Reclaim(store, 288, partial), Fault::Held, 104));
    CHECK(partial.bytes == 184 && partial.shortage == 104 && partial.heldGuid == kBlade.guid);
    CHECK(partial.fixed && !partial.readers && !partial.pending);
    OK(Prioritize(store, kBlade, Priority::Normal));
    Reclaimed freed{};
    OK(Reclaim(store, 104, freed));
    CHECK(freed.bytes == 104);
    CHECK(Matches(Acquire(store, Sample(1), host.info.version, main), Status::Unavailable, Fault::NotResident));
    CHECK(host.Load(Sample(1), 80, true));
    OK(Reclaim(store, 80, freed));
    CHECK(freed.bytes == 80);
    OK(Inspect(store, stats));
    CHECK(!stats.active && !stats.fixed && !stats.receipts && !stats.reserved && !stats.readers);
    printf("payload=%llu shortage=24 fixed=%llu notice=protected\n", static_cast<unsigned long long>(stats.peak),
           static_cast<unsigned long long>(partial.shortage));
    return true;
}

bool CancelReservations(Store& store) {
    Receipt queued{}, denied{};
    OK(Request(store, Sample(1), queued.Sink(), queued.token));
    CHECK(Limited(Request(store, Sample(2), denied.Sink(), denied.token), Fault::ScratchBudget, 56));
    CHECK(denied.token == RequestToken{} && !denied.delivered && !denied.settled);
    Stats stats{};
    OK(Inspect(store, stats));
    CHECK(stats.active == kStartup && stats.reserved == 80 && stats.scratch == 80 && stats.peak == 288);
    CHECK(stats.work == 1 && stats.receipts == 1);
    OK(Cancel(store, queued.token));
    CHECK(queued.valid && queued.settled == 1 && queued.status == Status::Cancelled && !queued.delivered);
    OK(Inspect(store, stats));
    CHECK(!stats.work && !stats.receipts && !stats.reserved && !stats.scratch);

    Receipt issued{};
    OK(Request(store, Sample(2), issued.Sink(), issued.token));
    Ticket ticket{};
    OK(TakeWork(store, ticket));
    OK(Cancel(store, issued.token));
    CHECK(issued.valid && issued.settled == 1 && issued.status == Status::Cancelled && !issued.delivered);
    OK(Inspect(store, stats));
    CHECK(stats.work == 1 && !stats.receipts && stats.reserved == 80 && stats.scratch == 80);
    OK(RunWork(store, ticket));
    uint32_t processed = 0;
    OK(PumpReads(store, 1, processed));
    CHECK(processed == 1 && issued.settled == 1 && !issued.delivered);
    OK(Inspect(store, stats));
    CHECK(!stats.work && !stats.receipts && !stats.reserved && !stats.scratch);
    CHECK(stats.active == kStartup && stats.peak == 288 && stats.late == 1);
    CHECK(Resident(store, Sample(2), false));
    return true;
}

bool ManyTextures(Host& host) {
    auto& store = *host.config.store;
    CHECK(CancelReservations(store));
    OK(Prioritize(store, kBlade, Priority::Fixed));
    OK(Prioritize(store, kMain, Priority::High));
    Lease second{}, third{};
    for (uint32_t i = 1; i <= 65; ++i) {
        const Key key = Sample(i);
        CHECK(host.Load(key, 80));
        Description description{};
        OK(Describe(store, key, description));
        CHECK(description.resident && description.pack == File::OnDemand && description.bytes == 80);
        Stats stats{};
        OK(Inspect(store, stats));
        CHECK(stats.active == kStartup + i * 80 && stats.peak == stats.active && stats.fixed == 104);
        CHECK(!stats.retired && !stats.evicted && !stats.receipts);
        if (i == 1) {
            OK(Prioritize(store, key, Priority::High));
        } else if (i == 2 || i == 3) {
            OK(Acquire(store, key, host.info.version, i == 2 ? second : third));
        }
    }
    CHECK(host.Load(kPreview, 104));
    Stats full{};
    OK(Inspect(store, full));
    CHECK(full.peak == kTotal && full.active == kTotal && full.readers == 2 && full.tables);
    CHECK(!full.work && !full.receipts && !full.reserved && !full.scratch);

    // 1 has higher priority, 2 is freshly read and 3 is held. First victim must be 4.
    View fresh{};
    OK(Read(store, second, fresh));
    CHECK(fresh.pixels && fresh.width == 2 && fresh.height == 2);
    OK(Release(store, second));
    Reclaimed victim{};
    OK(Reclaim(store, 1, victim));
    CHECK(victim.bytes == 80 && Resident(store, Sample(4), false));
    CHECK(Resident(store, Sample(1), true) && Resident(store, Sample(2), true));
    OK(Check(store, third, host.info.version));
    // Releasing a lease and changing policy do not count as payload reads.
    const Lease old = third;
    OK(Release(store, third));
    OK(Reclaim(store, 80, victim));
    CHECK(victim.bytes == 80 && Resident(store, Sample(3), false));
    OK(Prioritize(store, Sample(1), Priority::Normal));
    OK(Reclaim(store, 80, victim));
    CHECK(victim.bytes == 80 && Resident(store, Sample(1), false));
    CHECK(Resident(store, Sample(2), true) && Resident(store, kMain, true));

    constexpr uint64_t remaining = kTotal - 3 * 80;
    CHECK(Limited(Reclaim(store, remaining, victim), Fault::Held, 104));
    CHECK(victim.bytes == remaining - 104 && victim.heldGuid == kBlade.guid && victim.fixed);
    OK(Prioritize(store, kTip, Priority::Normal));
    OK(Reclaim(store, 104, victim));
    Stats empty{};
    OK(Inspect(store, empty));
    CHECK(!empty.readers && !empty.active && !empty.fixed && empty.evicted == kTotal && empty.peak == kTotal);

    // Reloading the identical block must not make a copied old reader valid again.
    CHECK(host.Load(Sample(3), 80));
    OK(Acquire(store, Sample(3), host.info.version, third));
    CHECK(old != third && Matches(Check(store, old, host.info.version), Status::Stale, Fault::Expired));
    OK(Read(store, third, fresh));
    CHECK(fresh.bytes == 80 && fresh.pixels);
    OK(Release(store, third));
    OK(Reclaim(store, 80, victim));
    printf("textures=66 peak=%llu evicted=%llu tables=%llu scratchShortage=56 late=%llu lru=4,3,1\n",
           static_cast<unsigned long long>(full.peak), static_cast<unsigned long long>(empty.evicted),
           static_cast<unsigned long long>(full.tables), static_cast<unsigned long long>(full.late));
    return true;
}

bool Run(const char* const* args, uint64_t capacity, bool (*exercise)(Host&)) {
    sample::Files files;
    MountInput input{};
    CHECK(sample::Parse(args, files, input));
    Host host;
    CHECK(host.Start(capacity));
    auto& store = *host.config.store;
    const Result result = Mount(store, input, host.info);
    Stats stats{};
    OK(Inspect(store, stats));
    if (!exercise) {
        CHECK(Limited(result, Fault::PayloadBudget, 1));
        CHECK(!stats.active && !stats.reserved && !stats.scratch && !files.refs.load());
        CHECK(Matches(Current(store, host.info), Status::Unavailable, Fault::Version));
    } else {
        OK(result);
        CHECK(host.info.entries == 68 && host.info.startup == 2 && host.info.onDemand == 66);
        CHECK(host.info.version.runtime == host.runtime && host.info.version.mount && !host.info.version.device);
        CHECK(stats.active == kStartup && stats.peak == kStartup && !stats.reserved && !stats.scratch);
        CHECK(!stats.fixed && !stats.readers && !stats.work && !stats.receipts && !stats.retired);
        nova::FrameReport idle{};
        OK(nova::RunHeadlessFrame(host.runtime, {++host.clock}, {}, idle));
        CHECK(!idle.entered && idle.closed && !idle.submitted && !host.calls);
        CHECK(idle.token.runtime == host.runtime && idle.token.frameId == host.clock);
        CHECK(files.refs.load() == 1 && host.Frame());
        const auto demand = files.Count(File::OnDemand);
        CHECK(!demand.sizes && !demand.reads && !demand.bytes);
        CHECK(files.Count(File::Startup).bytes == kStartup + 80);
        CHECK(exercise(host));
        OK(Inspect(store, stats));
        CHECK(!stats.active && !stats.fixed && !stats.retired && !stats.scratch && !stats.reserved);
        CHECK(!stats.readers && !stats.receipts && !stats.work && stats.peak <= capacity);
        printf("capacity=%llu startupRead=%llu demandRead=%llu frames=%llu\n",
               static_cast<unsigned long long>(capacity),
               static_cast<unsigned long long>(files.Count(File::Startup).bytes),
               static_cast<unsigned long long>(files.Count(File::OnDemand).bytes),
               static_cast<unsigned long long>(host.clock));
    }
    CHECK(host.Stop());
    CHECK(!files.refs.load() && files.retains.load() == files.releases.load());
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 7) {
        fprintf(stderr, "budget requires one multi delivery (six arguments)\n");
        return 2;
    }
    const auto args = argv + 1;
    if (!Run(args, kStartup - 1, nullptr) || !Run(args, kStartup, SharedSlices) ||
        !Run(args, kStartup + 80, Pressure) || !Run(args, kTotal, ManyTextures)) {
        return 1;
    }
    puts("budget=ok");
    return 0;
}
