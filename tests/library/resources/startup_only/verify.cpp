// LBRES-01/02. Two stores on one Runtime mount the same single-texture catalog.
// Only the first store installs the Runtime's frame maintenance callback.
#include "project/io.hpp"

#include <nova/resources_change.hpp>

#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
namespace r = resources;

#define REQUIRE(expr)                                                        \
    do {                                                                     \
        if (!(expr)) {                                                       \
            fprintf(stderr, "startup_only:%d failed %s\n", __LINE__, #expr); \
            exit(1);                                                         \
        }                                                                    \
    } while (false)
#define OK(expr) REQUIRE((expr).status == Status::Ok)

struct Host {
    r::ServiceConfig services[2]{};
    bool owned[2]{};
    RuntimeToken runtime{};

    static Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
        auto& host = *static_cast<Host*>(context);
        Status overall = Status::Ok;
        for (uint32_t i = 0; i < 2; ++i) {
            const Status status = r::ResourceService(&host.services[i], token, stage, host.owned[i]);
            if (overall == Status::Ok) {
                overall = status;
            }
        }
        return overall;
    }

    void Open() noexcept {
        const RuntimeConfig config{this, Lifecycle};
        services[0].limits.readers = 3;
        services[1].limits.readers = 5;
        REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
        REQUIRE(Start(runtime) == Status::Ok && owned[0] && owned[1]);
    }

    void Close() noexcept {
        REQUIRE(RequestStop(runtime) == Status::Ok);
        REQUIRE(Pump(runtime) == Status::Ok && !owned[0] && !owned[1]);
        REQUIRE(Release(runtime) == Status::Ok);
    }
};

struct Delivery {
    sample::Files files{};
    r::MountInput input{};
    void Parse(const char* const* args) noexcept {
        REQUIRE(sample::Parse(args, files, input));
    }
    void VerifyClosed() const noexcept {
        const auto demand = files.Count(r::File::OnDemand);
        REQUIRE(!demand.sizes && !demand.reads && !files.refs && files.retains == files.releases);
    }
};

void Pixel(r::Store& store, const r::Lease& lease, uint8_t red) noexcept {
    r::View view{};
    OK(r::Read(store, lease, view));
    REQUIRE(view.width == 2 && view.height == 2 && view.pixels && view.pixels[0] == red);
}

struct Inbox {
    RequestToken request{};
    r::Ticket ticket{};
    uint32_t delivered = 0;
    uint32_t settled = 0;

    static Status Deliver(void* context, RequestToken token, const r::Notice& notice) noexcept {
        Inbox& inbox = *static_cast<Inbox*>(context);
        REQUIRE(inbox.request == token && ++inbox.delivered == 1 && notice.result.status == Status::Ok);
        return Status::Ok;
    }
    static void Settle(void* context, RequestToken token, Status status) noexcept {
        Inbox& inbox = *static_cast<Inbox*>(context);
        REQUIRE(inbox.request == token && status == Status::Ok && ++inbox.settled == 1);
    }
    void StartRead(r::Store& store, const r::Key& key) noexcept {
        r::Reclaimed removed{};
        OK(r::Reclaim(store, 1, removed));
        REQUIRE(removed.bytes > 0);
        OK(r::Request(store, key, {this, 1, 1, nullptr, Deliver, Settle}, request));
        OK(r::TakeWork(store, ticket));
    }
    void Complete(r::Store& store) const noexcept {
        OK(r::RunWork(store, ticket));
        uint32_t processed = 0;
        OK(r::PumpReads(store, 1, processed));
        REQUIRE(processed == 1);
    }
};

Status Game(void*, const FrameView&) noexcept {
    return Status::Ok;
}

void CheckReaders(r::Store& a, r::Store& b, const r::Key& key, const r::Version& version) noexcept {
    for (uint32_t i = 0; i < 32; ++i) {
        r::Lease first{}, second{};
        OK(r::Acquire(a, key, version, first));
        OK(r::Acquire(b, key, version, second));
        auto wrong = first;
        REQUIRE(r::Release(b, wrong).status == Status::Stale && wrong == first);
        r::Lease extra{};
        REQUIRE(r::Retain(a, second, extra).status == Status::Stale && extra == r::Lease{});
        r::View view{};
        REQUIRE(r::Read(a, second, view).status == Status::Stale && !view.pixels);
        REQUIRE(r::Check(b, first, version).status == Status::Stale);
        Pixel(a, first, 40);
        Pixel(b, second, 40);
        OK(r::Release(a, first));
        OK(r::Release(b, second));
    }
}

void CheckReads(r::Store& a, r::Store& b, const r::Key& key, RuntimeToken token) noexcept {
    Inbox left{}, right{};
    left.StartRead(a, key);
    right.StartRead(b, key);
    REQUIRE(r::RunWork(b, left.ticket).status == Status::Stale);
    REQUIRE(r::RunWork(a, right.ticket).status == Status::Stale);
    right.Complete(b);
    left.Complete(a);
    FrameReport report{};
    REQUIRE(RunHeadlessFrame(token, {1}, {nullptr, Game}, report) == Status::Ok);
    REQUIRE(left.delivered == 1 && left.settled == 1 && right.delivered == 1 && right.settled == 1);
}

void CheckChange(r::Store& store, const r::Key& key, const r::Version& version, Delivery& next) noexcept {
    OK(r::EnableChanges(store));
    r::Batch batch{};
    OK(r::Track(store, {key}, batch));
    r::Lease before{};
    OK(r::AcquireBatch(store, batch, before));
    r::Change ticket{};
    r::Revision receipt{};
    next.files.missing = r::File::Startup;
    OK(r::QueueChange(store, version, next.input, ticket));
    REQUIRE(Pump(version.runtime) == Status::Pending && Pump(version.runtime) == Status::Ok);
    OK(r::InspectChange(store, ticket, receipt));
    REQUIRE(receipt.phase == r::Phase::Rejected && receipt.result.fault == r::Fault::Missing &&
            receipt.result.file == r::File::Startup && !next.files.refs);
    OK(r::Check(store, before, version));
    Pixel(store, before, 40);
    r::Stats stats{};
    OK(r::Inspect(store, stats));
    REQUIRE(!stats.reserved && !stats.retired);

    next.files.missing = r::File::None;
    ticket = {};
    OK(r::QueueChange(store, version, next.input, ticket));
    REQUIRE(Pump(version.runtime) == Status::Pending && Pump(version.runtime) == Status::Ok);
    OK(r::InspectChange(store, ticket, receipt));
    REQUIRE(receipt.phase == r::Phase::Ready);
    OK(r::Check(store, before, version));
    FrameReport report{};
    REQUIRE(RunHeadlessFrame(version.runtime, {2}, {nullptr, Game}, report) == Status::Ok);
    OK(r::InspectChange(store, ticket, receipt));
    REQUIRE(receipt.phase == r::Phase::Published && receipt.effective == report.token && receipt.bindings == 1);
    r::Lease after{};
    OK(r::AcquireBatch(store, batch, after));
    REQUIRE(after.version == receipt.after && after.version.revision != version.revision);
    REQUIRE(r::Check(store, before, version).status == Status::Stale);
    Pixel(store, after, 93);
    Pixel(store, before, 40);
    OK(r::Release(store, before));
    OK(r::Release(store, after));
    OK(r::Untrack(store, batch));
    REQUIRE(Pump(version.runtime) == Status::Ok);
    OK(r::Inspect(store, stats));
    REQUIRE(!stats.retired && !stats.readers && !stats.reserved && !stats.receipts && !stats.work);
}
} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc == 13);
    Host host{};
    Delivery current{}, next{};
    current.Parse(argv + 1);
    next.Parse(argv + 7);
    host.Open();
    auto& a = *host.services[0].store;
    auto& b = *host.services[1].store;
    r::MountInfo first{}, second{};
    current.files.shortRead = r::File::Startup;
    current.files.at = 0;
    const auto failure = r::Mount(a, current.input, first);
    REQUIRE(failure.fault == r::Fault::Truncated && failure.file == r::File::Startup && !current.files.refs);
    current.files.shortRead = r::File::None;
    OK(r::Mount(a, current.input, first));
    OK(r::Mount(b, current.input, second));
    REQUIRE(first.startup == 1 && !first.onDemand && first.entries == 1 && first.version == second.version);
    r::Key key{};
    constexpr char name[] = "garden:art/seed";
    OK(r::ResolveKey(a, name, sizeof(name) - 1, r::Kind::Texture, key));
    CheckReaders(a, b, key, first.version);
    CheckReads(a, b, key, host.runtime);
    CheckChange(a, key, first.version, next);
    host.Close();
    current.VerifyClosed();
    next.VerifyClosed();
    puts("startup_only passed: no demand I/O, independent readers/jobs, rollback, publication and retirement");
    return 0;
}
