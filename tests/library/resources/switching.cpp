#include "project/io.hpp"

#include <nova/resources_change.hpp>

#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;
using namespace nova::resources;

const char* step = "arguments";

[[noreturn]] void Fail(int line, const char* expression) noexcept {
    fprintf(stderr, "switching %s line %d failed %s\n", step, line, expression);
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
        fprintf(stderr, "status/fault=%u/%u expected=%u/%u file=%u guid=%016llx offset=%llu\n",
                static_cast<unsigned>(result.status), static_cast<unsigned>(result.fault),
                static_cast<unsigned>(status), static_cast<unsigned>(fault), static_cast<unsigned>(result.file),
                static_cast<unsigned long long>(result.guid), static_cast<unsigned long long>(result.offset));
        Fail(line, "result");
    }
}
#define OK(call) Expect((call), __LINE__)
#define REJECT(call, code, fault) Expect((call), __LINE__, Status::code, Fault::fault)

constexpr Key kTip{0xc300000000000012ull, 7, 1, Kind::Texture};
constexpr Key kZero{kTip.guid, 0, 1, Kind::Texture};

struct Package {
    sample::Files files{};
    MountInput input{};
};

void Pixel(Store& store, const Lease& reader, bool green) noexcept {
    View view{};
    OK(Read(store, reader, view));
    REQUIRE(view.pixels && view.width == 2 && view.height == 2 && view.sliceWidth == 1 && view.sliceHeight == 1);
    REQUIRE(view.pixels[0] == (green ? 0 : 255) && view.pixels[1] == (green ? 255 : 0) && view.pixels[2] == 0 &&
            view.pixels[3] == 255);
}

struct App {
    ServiceConfig service{};
    RuntimeToken runtime{};
    bool owns = false;
    FrameToken last{};
    MountInfo live{};
    Change ticket{};
    Batch batch{};
    // Hold draws from A, B and the return to A across later publications.
    Lease draws[3]{};
    uint32_t games = 0;
    uint32_t submissions = 0;
    uint32_t stale = 0;
    bool green = false;

    Store& Data() const noexcept {
        REQUIRE(service.store);
        return *service.store;
    }

    static Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
        auto& app = *static_cast<App*>(context);
        return ResourceService(&app.service, token, stage, app.owns);
    }

    void Open(const Package& first) noexcept {
        service.supports = sample::Supports;
        const RuntimeConfig config{this, Lifecycle};
        REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(config), &config, runtime) == Status::Ok);
        REQUIRE(Start(runtime) == Status::Ok && owns);
        OK(Mount(Data(), first.input, live));
        REQUIRE(EnableChanges(Data(), 0).status == Status::Invalid);
        REQUIRE(EnableChanges(Data(), kRequestCapacity + 1).status == Status::Invalid);
        OK(EnableChanges(Data(), 1));
        REQUIRE(EnableChanges(Data()).status == Status::Conflict);
        OK(Track(Data(), {kTip}, batch));
    }

    void Close() noexcept {
        REQUIRE(Pump(runtime) == Status::Ok);
        Stats stats{};
        OK(Inspect(Data(), stats));
        REQUIRE(!stats.active && !stats.readers && !stats.retired && !stats.scratch && !stats.reserved);
        REQUIRE(RequestStop(runtime) == Status::Ok && Pump(runtime) == Status::Ok);
        REQUIRE(!owns && !service.store && Release(runtime) == Status::Ok);
    }

    void CurrentFrame() const noexcept {
        MountInfo current{};
        OK(Current(Data(), current));
        REQUIRE(current.version == live.version && current.delivery == live.delivery);
        if (last.frameId) {
            MountInfo frame{};
            OK(FrameMount(Data(), last, frame));
            REQUIRE(frame.version == live.version && frame.delivery == live.delivery && frame.buildId == live.buildId);
        }
    }

    void VerifyBatch() const noexcept {
        if (batch == Batch{}) {
            return;
        }
        Selection selected{};
        OK(Selected(Data(), batch, selected));
        REQUIRE(selected.version == live.version && selected.actual == kTip && !selected.placeholder);
        Lease draw{};
        OK(AcquireBatch(Data(), batch, draw));
        REQUIRE(draw.version == live.version && draw.key == kTip);
        OK(Check(Data(), draw, live.version));
        Pixel(Data(), draw, green);
        OK(Release(Data(), draw));
    }

    static Status Game(void* context, const FrameView& frame) noexcept {
        auto& app = *static_cast<App*>(context);
        REQUIRE(frame.token == app.last && frame.token.frameId == app.games + 1);
        app.CurrentFrame();
        app.VerifyBatch();
        ++app.games;
        return Status::Ok;
    }

    // No device is involved. Validate detached draw inputs at the host submission boundary.
    static Status Submit(void* context, FrameToken token) noexcept {
        auto& app = *static_cast<App*>(context);
        REQUIRE(token == app.last && app.games == app.submissions + 1);
        app.CurrentFrame();
        for (uint32_t i = 0; i < 3; ++i) {
            const Lease& draw = app.draws[i];
            if (!draw.serial) {
                continue;
            }
            Pixel(app.Data(), draw, i == 1);
            if (draw.version == app.live.version) {
                OK(Check(app.Data(), draw, app.live.version));
            } else {
                REJECT(Check(app.Data(), draw, app.live.version), Stale, Version);
                REJECT(Check(app.Data(), draw, draw.version), Stale, Version);
                ++app.stale;
            }
        }
        ++app.submissions;
        return Status::Ok;
    }

    Revision Receipt(Phase expected) const noexcept {
        Revision receipt{};
        OK(InspectChange(Data(), ticket, receipt));
        if (receipt.phase != expected) {
            fprintf(stderr, "phase=%u expected=%u status/fault=%u/%u\n", static_cast<unsigned>(receipt.phase),
                    static_cast<unsigned>(expected), static_cast<unsigned>(receipt.result.status),
                    static_cast<unsigned>(receipt.result.fault));
            Fail(__LINE__, "phase");
        }
        REQUIRE(receipt.ticket == ticket && receipt.before.runtime == runtime && receipt.before.mount == ticket.base);
        if (expected != Phase::Published) {
            REQUIRE(receipt.before == live.version && receipt.after == Version{} && receipt.effective == FrameToken{});
        }
        return receipt;
    }

    void Queue(const MountInput& input) noexcept {
        const Change old = ticket;
        ticket = {};
        OK(QueueChange(Data(), live.version, input, ticket));
        REQUIRE(ticket.runtime == runtime && ticket.base == live.version.mount && ticket.serial && ticket != old);
        if (old != Change{}) {
            Revision expired{};
            REJECT(InspectChange(Data(), old, expired), Stale, Expired);
            REJECT(CancelChange(Data(), old), Stale, Expired);
        }
        REQUIRE(Receipt(Phase::Directory).result.status == Status::Pending);
    }

    void Prepare(Phase next) const noexcept {
        const Status expected = next == Phase::Ready ? Status::Ok : Status::Pending;
        REQUIRE(Pump(runtime) == expected);
        REQUIRE(Receipt(next).result.status == expected);
        CurrentFrame();
    }

    void NoFrame(FrameOpportunity attempt, Status reason) const noexcept {
        FrameToken out = last;
        REQUIRE(BeginFrame(runtime, attempt, out) == reason && out == FrameToken{});
        MountInfo none{};
        REQUIRE(FrameMount(Data(), {runtime, last.frameId + 1}, none).status == Status::Stale);
        CurrentFrame();
    }

    void Frame(const Package* publish = nullptr, bool toGreen = false) noexcept {
        const FrameToken previous = last;
        REQUIRE(BeginFrame(runtime, {1000 + last.frameId}, last) == Status::Ok);
        REQUIRE(last.runtime == runtime && last.frameId == previous.frameId + 1);
        MountInfo frame{};
        if (previous.frameId) {
            REQUIRE(FrameMount(Data(), previous, frame).status == Status::Stale);
        }
        FrameToken wrong = last;
        ++wrong.runtime.generation;
        REQUIRE(FrameMount(Data(), wrong, frame).status == Status::Stale);
        OK(FrameMount(Data(), last, frame));
        if (publish) {
            const Revision revision = Receipt(Phase::Published);
            OK(revision.result);
            REQUIRE(revision.before == live.version && revision.after == frame.version && revision.effective == last);
            REQUIRE(frame.version.mount > live.version.mount && frame.version.runtime == runtime &&
                    !frame.version.device);
            REQUIRE(frame.delivery == publish->input.delivery && frame.buildId == live.buildId);
            REQUIRE(frame.compatibility == live.compatibility && frame.target == live.target &&
                    frame.profile == live.profile);
            printf("published frame=%llu mount=%llu payload=%llu bindings=%u\n",
                   static_cast<unsigned long long>(last.frameId), static_cast<unsigned long long>(frame.version.mount),
                   static_cast<unsigned long long>(revision.payload), revision.bindings);
            live = frame;
            green = toGreen;
        }
        CurrentFrame();
        REQUIRE(DispatchFrame(runtime, last, {this, Game, Submit}) == Status::Ok);
        FrameReport report{};
        REQUIRE(EndFrame(runtime, last, report) == Status::Ok);
        REQUIRE(report.token == last && report.entered && report.closed && report.submitted &&
                report.firstError == Status::Ok);
        REQUIRE(games == last.frameId && submissions == games);
        CurrentFrame();
    }
};

constexpr Key kPreview{0xc300000000000022ull, 0, 0, Kind::Prefab};
constexpr uint64_t kStartupBytes = 80 + 104;
constexpr uint64_t kWithPreview = kStartupBytes + 104;

void LoadPreview(App& app) noexcept {
    step = "load preview";
    struct Inbox {
        RequestToken token{};
        Version expected{};
        bool received = false;
        bool settled = false;
    };
    Inbox inbox{{}, app.live.version};
    const Listener listener{
        &inbox,
        1,
        1,
        [](void*, uint64_t owner, uint64_t generation) noexcept { return owner == 1 && generation == 1; },
        [](void* context, RequestToken token, const Notice& notice) noexcept {
            Inbox& state = *static_cast<Inbox*>(context);
            REQUIRE(state.token == token && !state.received && !state.settled);
            REQUIRE(notice.key == kPreview && notice.version == state.expected);
            OK(notice.result);
            state.received = true;
            return Status::Ok;
        },
        [](void* context, RequestToken token, Status status) noexcept {
            Inbox& state = *static_cast<Inbox*>(context);
            REQUIRE(state.token == token && status == Status::Ok && state.received && !state.settled);
            state.settled = true;
        }};
    OK(Request(app.Data(), kPreview, listener, inbox.token));
    Ticket work{};
    OK(TakeWork(app.Data(), work));
    OK(RunWork(app.Data(), work));
    REQUIRE(Pump(app.runtime) == Status::Ok && !inbox.received);
    app.Frame();
    REQUIRE(inbox.settled);
    // Only resident, elevated entries carry over. Make the final pack part of preflight.
    OK(Prioritize(app.Data(), kPreview, Priority::High));
}

void CheckAdmission(App& app, const Package& target, const Package& halo) noexcept {
    step = "admission";
    Store& store = app.Data();
    Change out{};
    const Version& current = app.live.version;
    const auto stale = [&](const Version& bad) {
        REJECT(QueueChange(store, bad, target.input, out), Stale, Version);
        REQUIRE(out == Change{});
    };
    Version old = current;
    ++old.runtime.generation;
    stale(old);
    old = current;
    old.revision.bytes[31] ^= 1;
    stale(old);
    old = current;
    ++old.mount;
    stale(old);
    old = current;
    ++old.device;
    stale(old);
    const auto incompatible = [&](const MountInput& bad) {
        REJECT(QueueChange(store, current, bad, out), Incompatible, Version);
        REQUIRE(out == Change{});
    };
    incompatible(halo.input);
    MountInput bad = target.input;
    bad.target = bad.target == Target::Windows ? Target::Web : Target::Windows;
    incompatible(bad);
    bad = target.input;
    bad.profile = bad.profile == Profile::Shipping ? Profile::Development : Profile::Shipping;
    incompatible(bad);
    bad = target.input;
    ++bad.abi;
    incompatible(bad);
    REQUIRE(!halo.files.refs && !target.files.refs);
    REQUIRE(!halo.files.Count(File::Delivery).reads && !target.files.Count(File::Delivery).reads);
    const Change occupied{app.runtime, current.mount, 42};
    out = occupied;
    REJECT(QueueChange(store, current, target.input, out), Invalid, Argument);
    REQUIRE(out == occupied);
    app.CurrentFrame();
}

void Rejection(App& app, const Package& candidate, File file, Fault fault = Fault::Digest) noexcept {
    REQUIRE(Pump(app.runtime) == Status::Ok);
    const Revision rejected = app.Receipt(Phase::Rejected);
    Expect(rejected.result, __LINE__, Status::Invalid, fault);
    REQUIRE(rejected.result.file == file && !candidate.files.refs);
    Stats stats{};
    OK(Inspect(app.Data(), stats));
    REQUIRE(stats.active == kWithPreview && !stats.retired && !stats.reserved && !stats.scratch);
    app.Frame();
    REQUIRE(app.Receipt(Phase::Rejected).result.file == file);
}

void CheckCorruption(App& app, Package& target) noexcept {
    step = "bad delivery pin";
    MountInput bad = target.input;
    bad.delivery.bytes[31] ^= 1;
    app.Queue(bad);
    Rejection(app, target, File::Delivery);

    step = "corrupt catalog";
    target.files.corrupt = File::Catalog;
    app.Queue(target.input);
    Rejection(app, target, File::Catalog);

    step = "corrupt startup";
    target.files.corrupt = File::Startup;
    target.files.at = 144; // First pixel in the startup texture.
    app.Queue(target.input);
    app.Prepare(Phase::Startup);
    Rejection(app, target, File::Startup);

    step = "corrupt last pack";
    target.files.corrupt = File::OnDemand;
    target.files.at = 183; // Last byte of the 80 + 104 byte preview pack.
    app.Queue(target.input);
    app.Prepare(Phase::Startup);
    app.Prepare(Phase::OnDemand);
    Rejection(app, target, File::OnDemand, Fault::Block);
    target.files.corrupt = File::None;
    target.files.at = UINT64_MAX;
}

void Cancel(App& app, const Package& target) noexcept {
    OK(CancelChange(app.Data(), app.ticket));
    REJECT(app.Receipt(Phase::Cancelled).result, Cancelled, Cancelled);
    REJECT(CancelChange(app.Data(), app.ticket), Stale, Expired);
    REQUIRE(!target.files.refs && target.files.retains.load() == target.files.releases.load());
    Stats stats{};
    OK(Inspect(app.Data(), stats));
    REQUIRE(stats.active == kWithPreview && !stats.reserved && !stats.scratch && !stats.retired);
    app.CurrentFrame();
}

void PauseAndSwitch(App& app, const Package& target) noexcept {
    step = "paused cancellation";
    const uint32_t games = app.games;
    REQUIRE(SetSuspended(app.runtime, true) == Status::Ok);
    app.Queue(target.input);
    REQUIRE(target.files.refs == 1);
    Change duplicate{};
    REJECT(QueueChange(app.Data(), app.live.version, target.input, duplicate), Conflict, Held);
    REQUIRE(duplicate == Change{} && target.files.refs == 1);
    app.NoFrame({5000}, Status::Unavailable);
    REQUIRE(app.Receipt(Phase::Directory).result.status == Status::Pending);
    app.Prepare(Phase::Startup);
    Cancel(app, target);

    step = "cancel ready";
    app.Queue(target.input);
    app.Prepare(Phase::Startup);
    app.Prepare(Phase::OnDemand);
    app.Prepare(Phase::Ready);
    Cancel(app, target);

    step = "paused retry";
    const uint64_t startup = target.files.Count(File::Startup).bytes;
    const uint64_t demand = target.files.Count(File::OnDemand).bytes;
    app.Queue(target.input);
    app.Prepare(Phase::Startup);
    REQUIRE(target.files.Count(File::Startup).bytes == startup && target.files.Count(File::OnDemand).bytes == demand);
    app.Prepare(Phase::OnDemand);
    REQUIRE(target.files.Count(File::Startup).bytes == startup + 264 &&
            target.files.Count(File::OnDemand).bytes == demand);
    app.Prepare(Phase::Ready);
    app.Prepare(Phase::Ready);
    app.NoFrame({5000}, Status::Unavailable);
    app.VerifyBatch();
    REQUIRE(SetSuspended(app.runtime, false) == Status::Ok);
    app.NoFrame({5000, false}, Status::Unavailable);
    app.NoFrame({1}, Status::Invalid);
    REQUIRE(app.games == games && app.Receipt(Phase::Ready).result.status == Status::Ok);
    REQUIRE(target.files.Count(File::Startup).bytes == startup + 264 &&
            target.files.Count(File::OnDemand).bytes == demand + 184);
    step = "A to B";
    app.Frame(&target, true);
    const Revision published = app.Receipt(Phase::Published);
    REQUIRE(published.bindings == 1 && !published.placeholders && published.payload == kWithPreview);
    REQUIRE(app.stale == 1);
    REJECT(CancelChange(app.Data(), app.ticket), Stale, Expired);
    const FrameToken effective = app.last;
    app.Frame();
    REQUIRE(app.Receipt(Phase::Published).effective == effective);
}

void ReturnAndRemount(App& app, const Package& original) noexcept {
    step = "B to A with live frames";
    const Version first = app.draws[0].version;
    REQUIRE(first.revision != app.live.version.revision);
    OK(AcquireBatch(app.Data(), app.batch, app.draws[1]));
    app.Queue(original.input);
    // Each valid opportunity advances one stage. The first two frames must still see B.
    app.Frame();
    REQUIRE(app.Receipt(Phase::Startup).result.status == Status::Pending);
    app.Frame();
    REQUIRE(app.Receipt(Phase::OnDemand).result.status == Status::Pending);
    const uint32_t before = app.stale;
    app.Frame(&original);
    REQUIRE(app.stale == before + 2 && app.live.version.revision == first.revision && app.live.version != first);
    Change ignored{};
    REJECT(QueueChange(app.Data(), first, original.input, ignored), Stale, Version);
    REQUIRE(ignored == Change{} && app.Receipt(Phase::Published).effective == app.last);

    step = "same delivery, new mount";
    const Version second = app.live.version;
    OK(AcquireBatch(app.Data(), app.batch, app.draws[2]));
    app.Queue(original.input);
    app.Prepare(Phase::Startup);
    app.Prepare(Phase::OnDemand);
    app.Prepare(Phase::Ready);
    app.Frame(&original);
    REQUIRE(app.stale == before + 5 && app.live.version.revision == second.revision && app.live.version != second);
    REQUIRE(app.draws[2].key == app.draws[0].key && app.draws[2].version != first);
    for (Lease& lease : app.draws) {
        OK(Release(app.Data(), lease));
        REQUIRE(lease == Lease{});
    }
}

void ReplaceSelection(App& app, const Package& zero, const Package& empty) noexcept {
    step = "replace slice";
    OK(Prioritize(app.Data(), kPreview, Priority::Normal));
    const Batch retired = app.batch;
    OK(Untrack(app.Data(), app.batch));
    REQUIRE(app.batch == Batch{});
    app.Queue(zero.input);
    app.Prepare(Phase::Startup);
    app.Prepare(Phase::Ready);
    REQUIRE(app.Receipt(Phase::Ready).payload == kStartupBytes && !zero.files.Count(File::OnDemand).sizes);
    app.Frame(&zero);
    Description entry{};
    REJECT(Describe(app.Data(), kTip, entry), Invalid, LocalId);
    OK(Describe(app.Data(), kZero, entry));
    REQUIRE(entry.key == kZero && entry.resident);
    Batch selected{};
    OK(Track(app.Data(), {kZero}, selected));
    Lease reader{};
    REQUIRE(AcquireBatch(app.Data(), retired, reader).status == Status::Stale && reader == Lease{});
    OK(AcquireBatch(app.Data(), selected, reader));
    REQUIRE(reader.key == kZero && reader.version == app.live.version);
    Pixel(app.Data(), reader, false);
    OK(Release(app.Data(), reader));
    OK(Untrack(app.Data(), selected));

    step = "empty mount";
    app.Queue(empty.input);
    app.Prepare(Phase::Startup);
    app.Prepare(Phase::Ready);
    app.Frame(&empty);
    REQUIRE(!app.live.entries && !app.live.onDemand && !app.live.startup);
    REQUIRE(empty.files.Count(File::Startup).bytes == 80 && !empty.files.Count(File::OnDemand).sizes);
    REJECT(Describe(app.Data(), kZero, entry), Invalid, Key);
}
} // namespace

int main(int argc, char** argv) {
    REQUIRE(argc == 31);
    Package packages[5]{};
    const char* const* args = argv + 1;
    for (Package& package : packages) {
        REQUIRE(sample::Parse(args, package.files, package.input));
        args += 6;
    }
    auto& [a, b, zero, halo, empty] = packages;
    App app{};
    step = "first frame";
    app.Open(a);
    app.NoFrame({1000, false}, Status::Unavailable);
    app.Frame();
    OK(AcquireBatch(app.Data(), app.batch, app.draws[0]));
    CheckAdmission(app, b, halo);
    LoadPreview(app);
    CheckCorruption(app, b);
    PauseAndSwitch(app, b);
    ReturnAndRemount(app, a);
    ReplaceSelection(app, zero, empty);
    step = "stop";
    app.Close();
    for (const Package& package : packages) {
        REQUIRE(!package.files.refs && package.files.retains.load() == package.files.releases.load());
    }
    printf("frames=%u submissions=%u staleDraws=%u\n", app.games, app.submissions, app.stale);
    puts("switching=ok");
    return 0;
}
