#include "suite.hpp"

#if defined(NOVA_GRAPHICS_TESTS)
#include <string.h>

namespace check {
namespace {

enum Stage : uint32_t { Initial, Prepared, Losing, Restoring, Redrawing, Retrying, Late, Draining };
enum Value : uint32_t { Games, Invalidated, RebuiltDevice, Reads, InvalidNotice, Settled, Vendor, Adapter };

Status UnexpectedNotice(void* context, nova::RequestToken, const r::Notice&) noexcept {
    ++static_cast<Suite*>(context)->values[InvalidNotice];
    return Status::Failed;
}

void Settle(void* context, nova::RequestToken request, Status status) noexcept {
    auto& s = *static_cast<Suite*>(context);
    if (request != s.requests[0] || status != Status::Stale) {
        ++s.values[InvalidNotice];
    }
    ++s.values[Settled];
}

// Take work from A and let it remain issued across the device loss.
bool Issue(Suite& s) noexcept {
    constexpr r::Key preview{0xc300000000000022ull, 0, 0, r::Kind::Prefab};
    const r::Listener listener{&s, 1, s.runtime.generation, nullptr, UnexpectedNotice, Settle};
    NOVA_CHECK(r::Request(s.Assets(), preview, listener, s.requests[0]).status == Status::Ok);
    // The host can return this ticket if it stops before the next case step.
    NOVA_CHECK(r::TakeWork(s.Assets(), s.issued).status == Status::Ok);
    s.values[Reads] = s.files[0].Count(r::File::OnDemand).reads;
    NOVA_CHECK(s.issued.runtime == s.runtime && s.issued.mount == s.saved.mount.version.mount && s.issued.serial);
    return true;
}

bool ReturnWork(Suite& s) noexcept {
    const r::Ticket work = s.issued;
    s.issued = {};
    NOVA_CHECK(r::RunWork(s.Assets(), work).status == Status::Ok);
    NOVA_CHECK(s.files[0].Count(r::File::OnDemand).reads == s.values[Reads]);
    return true;
}

bool OldTokenIsStale(Suite& s) noexcept {
    bool completed = true;
    NOVA_CHECK(g::Completed(s.Screen(), s.saved.token, completed) == Status::Stale && completed);
    return true;
}

bool SameFrame(Suite& s) noexcept {
    NOVA_CHECK(s.games == s.values[Games] && s.frame == s.saved.frame && s.submissions == s.saved.submission);
    NOVA_CHECK(s.current.version == s.saved.mount.version && s.current.delivery == s.inputs[0].delivery);
    r::MountInfo frame{};
    NOVA_CHECK(r::FrameMount(s.Assets(), s.saved.frame, frame).status == Status::Ok &&
               frame.version == s.current.version);
    return true;
}

bool Submitted(Suite& s, uint32_t color, bool redraw) noexcept {
    const g::Receipt& row = s.receipt;
    NOVA_CHECK(row.frame == s.frame && row.mount.version == s.current.version && row.submission == s.submissions);
    NOVA_CHECK(row.target == s.config.surface.target && row.targetGeneration == s.config.surface.generation);
    NOVA_CHECK(row.redrawn == redraw && row.records == 2 && row.width == kWidth && row.height == kHeight);
    NOVA_CHECK(row.token.runtime == s.runtime && row.token.device == s.stats.device && row.token.epoch &&
               row.token.value);
    NOVA_CHECK(row.readback == Status::Ok && row.present == Status::Ok && s.Colors(color, color));
    nova::FrameToken first{};
    NOVA_CHECK(g::First(s.Screen(), kBlade, first) == Status::Ok &&
               first == (color == kGreen ? s.revision.effective : s.frame));
    return true;
}

bool AwaitCandidate(Suite& s) noexcept {
    NOVA_CHECK(SameFrame(s) && s.revision.ticket == s.ticket);
    NOVA_CHECK(s.revision.before == s.saved.mount.version && s.revision.after == r::Version{});
    NOVA_CHECK(s.stats.state == g::State::Ready);
    if (s.revision.phase != r::Phase::Ready) {
        NOVA_CHECK(s.revision.result.status == Status::Pending);
        return true;
    }
    NOVA_CHECK(s.stats.active && s.stats.candidate && s.files[1].refs == 1);
    if (s.stage == Prepared) {
        bool completed = false;
        NOVA_CHECK(g::Completed(s.Screen(), s.saved.token, completed) == Status::Ok);
        if (!completed || s.stats.pending) {
            return true;
        }
        s.values[Invalidated] = s.ticket.serial;
        NOVA_CHECK(Issue(s) && LoseDevice(s) == Status::Ok);
        s.stage = Losing;
        return true;
    }

    NOVA_CHECK(s.stage == Retrying && s.stats.device == s.values[RebuiltDevice]);
    NOVA_CHECK(s.Frame() && s.Refresh());
    NOVA_CHECK(s.games == s.values[Games] + 1 && s.frame.frameId == s.saved.frame.frameId + 1);
    NOVA_CHECK(s.revision.phase == r::Phase::Published && s.revision.effective == s.frame);
    NOVA_CHECK(s.revision.after == s.current.version && s.current.delivery == s.inputs[1].delivery);
    NOVA_CHECK(s.current.version.mount == s.saved.mount.version.mount + 1);
    NOVA_CHECK(Submitted(s, kGreen, false));
    s.stage = Late;
    return true;
}

bool AwaitLoss(Suite& s) noexcept {
    NOVA_CHECK(SameFrame(s));
    // A lost browser context may be visible to Inspect before maintenance
    // observes it. Never open a frame to make the pending change advance.
    if (s.revision.phase == r::Phase::Ready) {
        return true;
    }
    NOVA_CHECK(s.stats.state == g::State::Lost && s.stats.device == s.saved.token.device);
    NOVA_CHECK(s.revision.phase == r::Phase::Rejected && s.revision.ticket == s.ticket);
    NOVA_CHECK(s.revision.result.status == Status::Unavailable && s.revision.result.fault == r::Fault::Version);
    NOVA_CHECK(s.revision.after == r::Version{} && s.revision.effective == nova::FrameToken{});
    NOVA_CHECK(!s.stats.candidate && !s.files[1].refs && s.files[0].refs == 1);
    NOVA_CHECK(OldTokenIsStale(s));
    NOVA_CHECK(g::Redraw(s.Screen(), {}, s.receipt) == Status::Unavailable && s.receipt.token == s.saved.token);
    s.stage = Restoring;
    return true;
}

bool Restore(Suite& s) noexcept {
    NOVA_CHECK(SameFrame(s) && OldTokenIsStale(s));
    const Status status = RestoreSurface(s);
    if (status == Status::Pending) {
        return true;
    }
    NOVA_CHECK(status == Status::Ok);
    // Make it past the size and identity checks. A missing HWND or canvas
    // should fail in backend creation after dismantling the lost generation.
    g::Surface missing = s.config.surface;
    missing.window = nullptr;
    missing.canvas = nullptr;
    NOVA_CHECK(g::Recover(s.Screen(), missing) == Status::Invalid);
    NOVA_CHECK(s.Refresh() && SameFrame(s) && s.stats.state == g::State::Lost);
    NOVA_CHECK(s.stats.lastError == Status::Invalid && s.stats.abandoned && !s.stats.images);
    NOVA_CHECK(g::Redraw(s.Screen(), {}, s.receipt) == Status::Unavailable && s.receipt.token == s.saved.token);
    NOVA_CHECK(g::Recover(s.Screen(), s.config.surface) == Status::Ok);
    NOVA_CHECK(s.Refresh() && SameFrame(s) && s.stats.state == g::State::Ready);
    printf("recoveredAdapter vendor=0x%04x device=0x%04x\n", s.stats.adapterVendor, s.stats.adapterDevice);
    NOVA_CHECK(s.stats.adapterVendor == s.values[Vendor] && s.stats.adapterDevice == s.values[Adapter]);
    NOVA_CHECK(s.stats.device > s.saved.token.device && OldTokenIsStale(s));
    s.values[RebuiltDevice] = s.stats.device;
    s.stage = Redrawing;
    return true;
}

bool RepeatA(Suite& s) noexcept {
    NOVA_CHECK(SameFrame(s) && s.stats.device == s.values[RebuiltDevice]);
    // A's initial readback is also red. Clear it so stale pixels cannot pass.
    for (uint8_t& channel : s.pixels) {
        channel = 0;
    }
    const Status status = g::Redraw(s.Screen(), {s.pixels, sizeof(s.pixels)}, s.receipt);
    if (status == Status::Pending) {
        NOVA_CHECK(s.receipt.token == s.saved.token);
        return true;
    }
    NOVA_CHECK(status == Status::Ok);
    s.Log(s.receipt);
    NOVA_CHECK(s.Refresh() && SameFrame(s));
    NOVA_CHECK(Submitted(s, kRed, true) && OldTokenIsStale(s));
    NOVA_CHECK(s.receipt.token.device == s.values[RebuiltDevice]);
    const r::Change rejected = s.ticket;
    NOVA_CHECK(s.Queue(1) && s.ticket.serial != s.values[Invalidated]);
    r::Revision stale{};
    NOVA_CHECK(r::InspectChange(s.Assets(), rejected, stale).status == Status::Stale);
    NOVA_CHECK(r::CancelChange(s.Assets(), rejected).status == Status::Stale);
    s.stage = Retrying;
    return true;
}

using Readback = uint8_t[kWidth * kHeight * 4];

// GPU readback is synchronous. The application may deliver the captured bytes
// later, when the active device, submission or directory has already changed.
Status DeliverReadback(const Suite& s, const g::Receipt& incoming, const Readback& bytes, g::Receipt& accepted,
                       Readback& output) noexcept {
    if (incoming.readback != Status::Ok || incoming.width != kWidth || incoming.height != kHeight) {
        return Status::Invalid;
    }
    if (incoming.token.device != s.stats.device || incoming.token != s.receipt.token || incoming.frame != s.frame ||
        incoming.mount.version != s.current.version) {
        return Status::Stale;
    }
    memcpy(output, bytes, sizeof(output));
    accepted = incoming;
    return Status::Ok;
}

bool DelayedReadback(Suite& s) noexcept {
    g::Receipt latest{};
    Readback pixels{};
    NOVA_CHECK(DeliverReadback(s, s.receipt, s.pixels, latest, pixels) == Status::Ok);
    NOVA_CHECK(latest.token == s.receipt.token && !memcmp(pixels, s.pixels, sizeof(pixels)));
    NOVA_CHECK(s.saved.token.device != latest.token.device && memcmp(s.delayed, pixels, sizeof(pixels)));
    NOVA_CHECK(DeliverReadback(s, s.saved, s.delayed, s.receipt, s.pixels) == Status::Stale);
    NOVA_CHECK(s.receipt.token == latest.token && s.receipt.frame == latest.frame);
    NOVA_CHECK(!memcmp(pixels, s.pixels, sizeof(pixels)) && s.Colors(kGreen, kGreen));
    printf("delayedReadback source=sync delivery=application oldDevice=%llu currentDevice=%llu "
           "rejected=1 preservedBytes=%u tokenUnchanged=1\n",
           static_cast<unsigned long long>(s.saved.token.device), static_cast<unsigned long long>(latest.token.device),
           static_cast<unsigned>(sizeof(pixels)));
    return true;
}

bool ReturnOldReader(Suite& s) noexcept {
    NOVA_CHECK(s.stats.retired && s.files[0].refs == 1 && OldTokenIsStale(s));
    NOVA_CHECK(DelayedReadback(s));
    const g::Token latest = s.receipt.token;
    const r::Version active = s.current.version;
    r::Lease& lease = s.leases[0];
    r::View old{};
    NOVA_CHECK(r::Read(s.Assets(), lease, old).status == Status::Ok && old.pixels);
    NOVA_CHECK(old.pixels[0] == 255 && !old.pixels[1] && !old.pixels[2] && old.pixels[3] == 255);
    NOVA_CHECK(r::Check(s.Assets(), lease, active).status == Status::Stale);
    NOVA_CHECK(r::Release(s.Assets(), lease).status == Status::Ok && lease == r::Lease{});
    NOVA_CHECK(s.Refresh() && s.current.version == active && s.receipt.token == latest);
    NOVA_CHECK(Submitted(s, kGreen, false));
    NOVA_CHECK(r::Cancel(s.Assets(), s.requests[0]).status == Status::Stale);
    NOVA_CHECK(s.issued.serial && ReturnWork(s));
    NOVA_CHECK(s.games == s.values[Games] + 1 && !s.values[Settled] && !s.values[InvalidNotice]);
    // Dispatch the expired notice at the next cutoff. Only settlement may run.
    NOVA_CHECK(s.Frame() && s.Refresh() && s.values[Settled] == 1 && !s.values[InvalidNotice]);
    NOVA_CHECK(s.current.version == active && Submitted(s, kGreen, false));
    s.stage = Draining;
    return true;
}

bool Drain(Suite& s) noexcept {
    bool complete = false;
    NOVA_CHECK(g::Completed(s.Screen(), s.receipt.token, complete) == Status::Ok);
    NOVA_CHECK(OldTokenIsStale(s) && Submitted(s, kGreen, false));
    NOVA_CHECK(s.games == s.values[Games] + 2 && s.stats.device == s.values[RebuiltDevice]);
    if (!complete || s.stats.pending || s.stats.retired || s.files[0].refs) {
        return true;
    }
    r::Stats cpu{};
    NOVA_CHECK(r::Inspect(s.Assets(), cpu).status == Status::Ok && cpu.late == 1);
    NOVA_CHECK(!cpu.work && !cpu.receipts && !cpu.retired && !cpu.scratch && !cpu.reserved);
    NOVA_CHECK(!s.stats.candidate && !s.stats.staging && s.files[1].refs == 1);
    NOVA_CHECK(s.files[0].retains == s.files[0].releases && s.values[Settled] == 1 && !s.values[InvalidNotice]);
    printf("loss device=%llu->%llu rejected=%llu retry=%llu redraw=red/red redrawGames=0 "
           "published=green/green stale=isolated late=1 lateReads=0 retired=0\n",
           static_cast<unsigned long long>(s.saved.token.device), static_cast<unsigned long long>(s.stats.device),
           static_cast<unsigned long long>(s.values[Invalidated]), static_cast<unsigned long long>(s.ticket.serial));
    return s.Done();
}

} // namespace

bool Loss(Suite& s) noexcept {
    switch (s.stage) {
        case Initial:
            NOVA_CHECK(s.stats.state == g::State::Ready && s.Frame() && s.Refresh());
            NOVA_CHECK(Submitted(s, kRed, false) && s.current.delivery == s.inputs[0].delivery);
            s.saved = s.receipt;
            memcpy(s.delayed, s.pixels, sizeof(s.delayed));
            s.values[Games] = s.games;
            s.values[Vendor] = s.stats.adapterVendor;
            s.values[Adapter] = s.stats.adapterDevice;
            NOVA_CHECK(r::Acquire(s.Assets(), kBlade, s.current.version, s.leases[0]).status == Status::Ok);
            NOVA_CHECK(s.Queue(1));
            s.stage = Prepared;
            return true;
        case Prepared:
        case Retrying:
            return AwaitCandidate(s);
        case Losing:
            return AwaitLoss(s);
        case Restoring:
            return Restore(s);
        case Redrawing:
            return RepeatA(s);
        case Late:
            return ReturnOldReader(s);
        case Draining:
            return Drain(s);
        default:
            return Report(false, __FILE__, __LINE__, "loss stage");
    }
}
} // namespace check
#endif
