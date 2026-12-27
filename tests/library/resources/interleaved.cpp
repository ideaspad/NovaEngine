#include "project/io.hpp"

#include <nova/resources_change.hpp>

#include <stdio.h>
#include <stdlib.h>

namespace nova::resources {
namespace {
constexpr Key kImage{0xc300000000000012ull, 0, 0, Kind::Texture};
constexpr Key kTip{kImage.guid, 7, 1, Kind::Texture};
constexpr Key kAbsent{kImage.guid, 8, 1, Kind::Texture};

void Require(bool valid, int line, const char* expression) noexcept {
    if (!valid) {
        fprintf(stderr, "interleaved.cpp:%d failed %s\n", line, expression);
        exit(1);
    }
}
#define NOVA_REQUIRE(expression) Require((expression), __LINE__, #expression)

struct Input {
    sample::Files files{};
    MountInput mount{};

    void Open(const char* const* args) noexcept {
        NOVA_REQUIRE(sample::Parse(args, files, mount));
    }

    void CheckClosed() const noexcept {
        NOVA_REQUIRE(!files.refs && files.retains.load() == files.releases.load());
        NOVA_REQUIRE(!files.Count(File::OnDemand).reads);
    }
};

struct Host {
    ServiceConfig config{};
    RuntimeToken token{};
    bool owns = false;
    uint64_t clock = 0;

    static Status Lifecycle(void* context, RuntimeToken runtime, Stage stage) noexcept {
        Host& host = *static_cast<Host*>(context);
        return ResourceService(&host.config, runtime, stage, host.owns);
    }

    Store& Data() const noexcept {
        NOVA_REQUIRE(owns && config.store);
        return *config.store;
    }

    Version Open(const Input& input) noexcept {
        config.limits.readers = 3;
        config.supports = sample::Supports;
        const RuntimeConfig service{this, Lifecycle};
        NOVA_REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(service), &service, token) == Status::Ok);
        NOVA_REQUIRE(Start(token) == Status::Ok);
        MountInfo first{};
        NOVA_REQUIRE(Mount(Data(), input.mount, first).status == Status::Ok);
        NOVA_REQUIRE(first.version.runtime == token && first.delivery == input.mount.delivery);
        NOVA_REQUIRE(EnableChanges(Data()).status == Status::Ok);
        return first.version;
    }

    void Stop() noexcept {
        NOVA_REQUIRE(RequestStop(token) == Status::Ok && Pump(token) == Status::Ok);
        NOVA_REQUIRE(!owns && !config.store);
        NOVA_REQUIRE(Release(token) == Status::Ok);
    }

    Version CurrentVersion() const noexcept {
        MountInfo info{};
        NOVA_REQUIRE(Current(Data(), info).status == Status::Ok);
        NOVA_REQUIRE(info.version.runtime == token);
        return info.version;
    }

    static Status ObserveFrame(void* context, const FrameView& frame) noexcept {
        const Host& host = *static_cast<Host*>(context);
        MountInfo info{};
        NOVA_REQUIRE(FrameMount(host.Data(), frame.token, info).status == Status::Ok);
        NOVA_REQUIRE(info.version == host.CurrentVersion());
        return Status::Ok;
    }

    FrameToken Frame() noexcept {
        FrameReport report{};
        NOVA_REQUIRE(RunHeadlessFrame(token, {++clock}, {this, ObserveFrame}, report) == Status::Ok);
        NOVA_REQUIRE(report.entered && report.closed && report.token.runtime == token);
        return report.token;
    }

    Revision InspectTicket(Change ticket) const noexcept {
        Revision receipt{};
        NOVA_REQUIRE(InspectChange(Data(), ticket, receipt).status == Status::Ok);
        NOVA_REQUIRE(receipt.ticket == ticket && receipt.before.runtime == token &&
                     receipt.before.mount == ticket.base);
        return receipt;
    }

    Change Queue(const Input& input) const noexcept {
        const Version version = CurrentVersion();
        Change ticket{};
        NOVA_REQUIRE(QueueChange(Data(), version, input.mount, ticket).status == Status::Ok);
        NOVA_REQUIRE(ticket.runtime == token && ticket.base == version.mount && ticket.serial);
        NOVA_REQUIRE(InspectTicket(ticket).phase == Phase::Directory);
        return ticket;
    }

    void CheckBusy(const Input& other) const noexcept {
        const uint32_t retains = other.files.retains.load();
        Change rejected{};
        NOVA_REQUIRE(QueueChange(Data(), CurrentVersion(), other.mount, rejected).status == Status::Conflict);
        NOVA_REQUIRE(rejected == Change{} && other.files.retains == retains);
    }

    Revision Prepare(Change ticket, Phase target = Phase::Ready) const noexcept {
        const Version base = CurrentVersion();
        // These samples need only the directory and startup pack. Bound retries
        // so a preparation stage that stops advancing fails this test.
        for (uint32_t i = 0; i < 4; ++i) {
            const Status status = Pump(token);
            const Revision receipt = InspectTicket(ticket);
            NOVA_REQUIRE(CurrentVersion() == base && receipt.before == base);
            NOVA_REQUIRE(receipt.after == Version{} && receipt.effective == FrameToken{});
            if (receipt.phase == target) {
                if (target == Phase::Ready) {
                    NOVA_REQUIRE(status == Status::Ok && receipt.result.status == Status::Ok);
                } else {
                    NOVA_REQUIRE(receipt.result.status != Status::Ok && receipt.result.status != Status::Pending);
                }
                return receipt;
            }
            NOVA_REQUIRE(status == Status::Pending && receipt.result.status == Status::Pending);
        }
        NOVA_REQUIRE(false);
        return {};
    }
};

void CheckPixels(Store& store, const Lease& lease, bool green) noexcept {
    View view{};
    NOVA_REQUIRE(Read(store, lease, view).status == Status::Ok);
    NOVA_REQUIRE(view.width == 2 && view.height == 2 && view.pixels);
    NOVA_REQUIRE(view.pixels[0] == (green ? 0 : 255) && view.pixels[1] == (green ? 255 : 0));
    NOVA_REQUIRE(view.pixels[2] == 0 && view.pixels[3] == 255);
}

void CheckBatch(const Host& host, Batch batch, Key actual, bool placeholder, bool green) noexcept {
    Store& store = host.Data();
    Selection selected{};
    NOVA_REQUIRE(Selected(store, batch, selected).status == Status::Ok);
    NOVA_REQUIRE(selected.actual == actual && selected.placeholder == placeholder);
    NOVA_REQUIRE(selected.version == host.CurrentVersion());
    Lease lease{};
    NOVA_REQUIRE(AcquireBatch(store, batch, lease).status == Status::Ok);
    NOVA_REQUIRE(lease.key == actual && lease.version == selected.version);
    CheckPixels(store, lease, green);
    NOVA_REQUIRE(Release(store, lease).status == Status::Ok);
}

void RejectForeign(const Host& host, Change ticket, Batch batch, const Lease& lease, FrameToken frame) noexcept {
    Store& store = host.Data();
    Revision receipt{};
    Selection selection{};
    MountInfo info{};
    Lease acquired{};
    NOVA_REQUIRE(InspectChange(store, ticket, receipt).status == Status::Stale);
    NOVA_REQUIRE(CancelChange(store, ticket).status == Status::Stale);
    NOVA_REQUIRE(Selected(store, batch, selection).status == Status::Stale);
    NOVA_REQUIRE(AcquireBatch(store, batch, acquired).status == Status::Stale && acquired == Lease{});
    NOVA_REQUIRE(Untrack(store, batch).status == Status::Stale);
    NOVA_REQUIRE(FrameMount(store, frame, info).status == Status::Stale);
    Lease copy = lease;
    NOVA_REQUIRE(Release(store, copy).status == Status::Stale && copy == lease);
}

struct ReturnReader {
    Store& store;
    Lease& reader;
    uint32_t calls = 0;

    static void BeforeRead(void* context, File file, uint64_t, uint64_t, uint32_t) noexcept {
        ReturnReader& hook = *static_cast<ReturnReader*>(context);
        if (file != File::Delivery) {
            return;
        }
        ++hook.calls;
        NOVA_REQUIRE(hook.calls == 1 && hook.reader.serial);
        NOVA_REQUIRE(Release(hook.store, hook.reader).status == Status::Ok && hook.reader == Lease{});
        // Returning the old reader must not clear the operation's reentry guard.
        Batch nested{};
        NOVA_REQUIRE(Track(hook.store, {kTip}, nested).status == Status::Reentrant && nested == Batch{});
    }
};

void Interleaved(Input& red, Input& green, Input& empty) noexcept {
    Host left{};
    Host right{};
    const Version a = left.Open(red);
    const Version b = right.Open(red);
    NOVA_REQUIRE(a.runtime != b.runtime && a.revision == b.revision && a.mount == b.mount);
    Batch first{};
    Batch peer{};
    NOVA_REQUIRE(Track(left.Data(), {kImage}, first).status == Status::Ok);
    NOVA_REQUIRE(Track(right.Data(), {kImage}, peer).status == Status::Ok);
    Lease detached{};
    NOVA_REQUIRE(AcquireBatch(left.Data(), first, detached).status == Status::Ok);
    Lease peerReader{};
    NOVA_REQUIRE(AcquireBatch(right.Data(), peer, peerReader).status == Status::Ok);
    NOVA_REQUIRE(peerReader.serial == detached.serial);
    const Lease oldReader = detached;
    const FrameToken oldFrame = left.Frame();
    const FrameToken peerFrame = right.Frame();
    const Change change = left.Queue(green);
    const Change other = right.Queue(green);
    NOVA_REQUIRE(change.serial == other.serial && first.serial == peer.serial && oldFrame.frameId == peerFrame.frameId);
    RejectForeign(right, change, first, detached, oldFrame);
    CheckPixels(right.Data(), peerReader, false);
    NOVA_REQUIRE(Release(right.Data(), peerReader).status == Status::Ok);
    left.CheckBusy(empty);
    NOVA_REQUIRE(right.InspectTicket(other).phase == Phase::Directory);
    NOVA_REQUIRE(SetSuspended(right.token, true) == Status::Ok);
    right.Prepare(other);
    right.CheckBusy(empty);
    NOVA_REQUIRE(left.InspectTicket(change).phase == Phase::Directory && green.files.refs == 2);
    NOVA_REQUIRE(CancelChange(right.Data(), other).status == Status::Ok);
    const Revision cancelled = right.InspectTicket(other);
    NOVA_REQUIRE(cancelled.phase == Phase::Cancelled && cancelled.result.status == Status::Cancelled);
    NOVA_REQUIRE(cancelled.after == Version{} && cancelled.effective == FrameToken{});
    NOVA_REQUIRE(green.files.refs == 1 && SetSuspended(right.token, false) == Status::Ok);
    right.Frame();
    NOVA_REQUIRE(right.CurrentVersion() == b);
    CheckBatch(right, peer, kImage, false, false);

    // Fill all three reader slots so the replacement must reuse the old
    // binding's slot. Only its serial, slice and fallback decision change.
    const Revision ready = left.Prepare(change);
    NOVA_REQUIRE(ready.bindings == 1 && !ready.placeholders);
    const uint64_t deliveryReads = green.files.Count(File::Delivery).reads;
    const uint64_t startupReads = green.files.Count(File::Startup).reads;
    const uint64_t catalogReads = green.files.Count(File::Catalog).reads;
    Lease pin{};
    NOVA_REQUIRE(AcquireBatch(left.Data(), first, pin).status == Status::Ok);
    const Batch oldBatch = first;
    NOVA_REQUIRE(Untrack(left.Data(), first).status == Status::Ok);
    Batch replacement{};
    NOVA_REQUIRE(Track(left.Data(), {kAbsent, kTip}, replacement).status == Status::Ok);
    NOVA_REQUIRE(replacement != oldBatch);
    Batch staleBatch = oldBatch;
    NOVA_REQUIRE(Untrack(left.Data(), staleBatch).status == Status::Stale);
    NOVA_REQUIRE(Release(left.Data(), pin).status == Status::Ok);
    CheckBatch(left, replacement, kTip, true, false);
    const FrameToken effective = left.Frame();
    const Revision published = left.InspectTicket(change);
    NOVA_REQUIRE(published.phase == Phase::Published && published.effective == effective);
    NOVA_REQUIRE(published.bindings == 1 && published.placeholders == 1);
    NOVA_REQUIRE(published.after == left.CurrentVersion() && published.after.revision != a.revision);
    NOVA_REQUIRE(green.files.Count(File::Delivery).reads == deliveryReads);
    NOVA_REQUIRE(green.files.Count(File::Startup).reads == startupReads);
    NOVA_REQUIRE(green.files.Count(File::Catalog).reads == catalogReads);
    CheckBatch(left, replacement, kTip, true, true);
    CheckPixels(left.Data(), detached, false);
    NOVA_REQUIRE(Check(left.Data(), detached, a).status == Status::Stale);
    NOVA_REQUIRE(right.CurrentVersion() == b && right.InspectTicket(other).phase == Phase::Cancelled);
    CheckBatch(right, peer, kImage, false, false);

    // The empty directory cannot satisfy either side of the live choice.
    // Its source callback synchronously returns the last reader of the red version.
    const Change missing = left.Queue(empty);
    Revision stale{};
    NOVA_REQUIRE(InspectChange(left.Data(), change, stale).status == Status::Stale);
    ReturnReader hook{left.Data(), detached};
    empty.files.hookContext = &hook;
    empty.files.beforeRead = ReturnReader::BeforeRead;
    const Result rejected = left.Prepare(missing, Phase::Rejected).result;
    NOVA_REQUIRE(rejected.status == Status::Invalid && rejected.fault == Fault::Key);
    NOVA_REQUIRE(rejected.file == File::Catalog && rejected.guid == kImage.guid);
    empty.files.beforeRead = nullptr;
    empty.files.hookContext = nullptr;
    NOVA_REQUIRE(hook.calls == 1 && detached == Lease{} && !empty.files.refs);
    left.Frame();
    NOVA_REQUIRE(left.CurrentVersion() == published.after);
    CheckBatch(left, replacement, kTip, true, true);
    Stats stats{};
    NOVA_REQUIRE(Inspect(left.Data(), stats).status == Status::Ok && !stats.retired && !stats.reserved);
    const Change recover = left.Queue(red);
    left.Prepare(recover);
    const FrameToken recovered = left.Frame();
    NOVA_REQUIRE(left.InspectTicket(recover).effective == recovered);
    NOVA_REQUIRE(left.CurrentVersion().revision == a.revision && left.CurrentVersion() != a);
    CheckBatch(left, replacement, kTip, true, false);

    // Reuse the runtime slot while the other service remains alive. Its
    // generation must protect even the first batch, change and frame numbers.
    left.Stop();
    NOVA_REQUIRE(right.CurrentVersion() == b);
    const Version fresh = left.Open(red);
    NOVA_REQUIRE(fresh.runtime.id == a.runtime.id && fresh.runtime.generation != a.runtime.generation);
    Batch current{};
    NOVA_REQUIRE(Track(left.Data(), {kImage}, current).status == Status::Ok);
    Lease freshReader{};
    NOVA_REQUIRE(AcquireBatch(left.Data(), current, freshReader).status == Status::Ok);
    NOVA_REQUIRE(freshReader.serial == oldReader.serial);
    const FrameToken restarted = left.Frame();
    const Change queued = left.Queue(green);
    NOVA_REQUIRE(current.serial == oldBatch.serial && queued.serial == change.serial);
    NOVA_REQUIRE(restarted.frameId == oldFrame.frameId && queued.base == change.base);
    RejectForeign(left, change, oldBatch, oldReader, oldFrame);
    CheckPixels(left.Data(), freshReader, false);
    NOVA_REQUIRE(Release(left.Data(), freshReader).status == Status::Ok);
    NOVA_REQUIRE(left.InspectTicket(queued).phase == Phase::Directory);
    left.Prepare(queued);
    left.Frame();
    CheckBatch(left, current, kImage, false, true);
    CheckBatch(right, peer, kImage, false, false);
    NOVA_REQUIRE(right.CurrentVersion() == b && right.InspectTicket(other).phase == Phase::Cancelled);
    left.Stop();
    right.Stop();
}
} // namespace
} // namespace nova::resources

int main(int argc, char** argv) {
    using namespace nova::resources;
    NOVA_REQUIRE(argc == 19);
    Input red{};
    Input green{};
    Input empty{};
    red.Open(argv + 1);
    green.Open(argv + 7);
    empty.Open(argv + 13);
    Interleaved(red, green, empty);
    red.CheckClosed();
    green.CheckClosed();
    empty.CheckClosed();
    puts("interleaved=ok");
    return 0;
}
