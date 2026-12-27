#include "suite.hpp"

#include <inttypes.h>
#include <string.h>

namespace check {
namespace {
enum Stage : uint32_t { Initial, ToGreen, HoldRed, ToRed, DrainGreen, DrainRed };
enum Order : uint32_t { GpuFirst, ReaderFirst };
constexpr uint64_t kBytes = 2 * 2 * 4;

bool Observe(Suite& s, Order order, const char* point, g::Token token, bool& complete) noexcept {
    NOVA_CHECK(g::Completed(s.Screen(), token, complete) == Status::Ok);
    NOVA_CHECK(s.Refresh());
    const auto& stats = s.stats;
    printf("retire order=%s point=%s tick=%u frame=%" PRIu64 " mount=%" PRIu64 " token=%" PRIu64
           " complete=%u reader=%u pending=%u deferred=%u retired=%" PRIu64 " reclaimed=%" PRIu64 "\n",
           order == GpuFirst ? "gpu-first" : "reader-first", point, s.ticks, s.frame.frameId, s.current.version.mount,
           token.value, complete ? 1u : 0u, s.leases[order].serial ? 1u : 0u, stats.pending, stats.deferred,
           stats.retired, stats.reclaimed);
    NOVA_CHECK(stats.state == g::State::Ready && !stats.quarantined && !stats.abandoned);
    NOVA_CHECK(stats.active == kBytes && stats.retired == kBytes * stats.deferred);
    return true;
}

bool StartSwitch(Suite& s, Order order) noexcept {
    auto& lease = s.leases[order];
    NOVA_CHECK(r::Acquire(s.Assets(), kBlade, s.current.version, lease).status == Status::Ok);
    r::View view{};
    NOVA_CHECK(r::Read(s.Assets(), lease, view).status == Status::Ok);
    NOVA_CHECK(view.width == 2 && view.height == 2 && view.pixels);
    NOVA_CHECK(view.pixels[0] == (order == GpuFirst ? 255 : 0) && view.pixels[1] == (order == GpuFirst ? 0 : 255));
    NOVA_CHECK(s.Frame(2, false));
    const auto& draw = s.receipt;
    NOVA_CHECK(draw.frame == s.frame && draw.mount.version == lease.version && draw.records == 2);
    NOVA_CHECK(draw.present == Status::Ok && draw.readback == Status::Unavailable && !draw.redrawn);
    NOVA_CHECK(s.Queue(order == GpuFirst ? 1 : 0));
    bool complete = false;
    NOVA_CHECK(Observe(s, order, "submitted", draw.token, complete));
    s.stage = order == GpuFirst ? ToGreen : ToRed;
    return true;
}

bool Publish(Suite& s, Order order) noexcept {
    NOVA_CHECK(s.revision.phase != r::Phase::Rejected && s.revision.phase != r::Phase::Cancelled);
    if (s.revision.phase != r::Phase::Ready) {
        return true;
    }
    // The upload may already have completed every earlier draw on this queue.
    // Give the old image a fresh last use without a readback or another game tick.
    g::Receipt last{};
    NOVA_CHECK(g::Redraw(s.Screen(), {}, last) == Status::Ok);
    NOVA_CHECK(last.redrawn && last.frame == s.frame && last.mount.version == s.leases[order].version);
    NOVA_CHECK(last.readback == Status::Unavailable && last.present == Status::Ok);
    NOVA_CHECK(last.token.value > s.receipt.token.value && last.records == 2);
    bool complete = false;
    if (order == GpuFirst) {
        s.saved = last;
        NOVA_CHECK(Observe(s, order, "redrawn", last.token, complete));
    } else {
        // Return the independent reader before any wait. A fast device can
        // already be done. Record its observation without forcing either order.
        NOVA_CHECK(r::Release(s.Assets(), s.leases[order]).status == Status::Ok);
        NOVA_CHECK(s.leases[order] == r::Lease{});
        NOVA_CHECK(last.token.runtime == s.saved.token.runtime && last.token.device == s.saved.token.device &&
                   last.token.epoch == s.saved.token.epoch);
        s.values[0] = last.token.value;
        NOVA_CHECK(Observe(s, order, "released", last.token, complete));
    }
    s.Log(last);
    NOVA_CHECK(s.Frame(0, false));
    NOVA_CHECK(Observe(s, order, "published", last.token, complete));
    NOVA_CHECK(s.revision.phase == r::Phase::Published && s.revision.effective == s.frame);
    NOVA_CHECK(s.revision.before == last.mount.version && s.revision.after == s.current.version);
    NOVA_CHECK(!s.stats.candidate && s.stats.retired + s.stats.reclaimed == (order == GpuFirst ? 1 : 2) * kBytes);
    if (!complete) {
        NOVA_CHECK(!s.stats.reclaimed && s.stats.pending);
    }
    s.stage = order == GpuFirst ? HoldRed : DrainGreen;
    return true;
}

bool StillHeld(Suite& s) noexcept {
    const auto& lease = s.leases[GpuFirst];
    r::View view{};
    NOVA_CHECK(r::Read(s.Assets(), lease, view).status == Status::Ok);
    NOVA_CHECK(view.pixels && view.pixels[0] == 255 && view.pixels[1] == 0);
    NOVA_CHECK(r::Check(s.Assets(), lease, s.current.version).status == Status::Stale);
    NOVA_CHECK(s.stats.deferred && s.stats.retired >= kBytes);
    return true;
}

bool RejectOldThenDraw(Suite& s) noexcept {
    // The revision, key and device match again. Submit a still-readable
    // original binding against the new mount in a valid current frame.
    const auto& old = s.leases[GpuFirst];
    w::DirectDraw item{};
    item.texture.key = {old.key.guid, old.key.localId, old.key.hasLocalId, old.key.variant};
    item.texture.lease = old.serial;
    w::DrawSpan span{};
    span.direct = &item;
    span.count = 1;
    const w::DrawView view{1, 1, 1, 0, &span, 1};
    w::DrawRequest request{};
    request.frame = s.frame;
    request.submission = s.submissions + 1;
    request.views = &view;
    request.viewCount = 1;
    memcpy(request.buildId, s.current.buildId.bytes, sizeof(request.buildId));
    const auto resources = r::WorldResources(s.resources);
    NOVA_CHECK(resources.current(resources.context, request.version) == Status::Ok);
    item.texture.version = request.version;
    item.texture.version.mount = old.version.mount;
    g::Receipt untouched = s.saved;
    NOVA_CHECK(g::Draw(s.Screen(), s.Worlds(), s.frame, request, {}, untouched) == Status::Stale);
    NOVA_CHECK(untouched.token == s.saved.token && untouched.frame == s.saved.frame);
    return s.scenes.Draw(s);
}

bool FinishGreen(Suite& s) noexcept {
    g::Token token = s.saved.token;
    token.value = s.values[0];
    bool complete = false;
    NOVA_CHECK(g::Completed(s.Screen(), token, complete) == Status::Ok);
    NOVA_CHECK(s.stats.retired + s.stats.reclaimed == 2 * kBytes);
    if (!complete) {
        NOVA_CHECK(s.stats.deferred == 2 && !s.stats.reclaimed);
        return true;
    }
    if (s.stats.deferred != 1 || s.stats.pending) {
        return true;
    }
    NOVA_CHECK(Observe(s, ReaderFirst, "drained", token, complete) && complete);
    NOVA_CHECK(s.stats.reclaimed == kBytes && s.stats.retired == kBytes);
    const auto& old = s.leases[GpuFirst];
    NOVA_CHECK(old.version.mount != s.current.version.mount && old.version.revision == s.current.version.revision);
    NOVA_CHECK(old.version.runtime == s.current.version.runtime && old.version.device == s.current.version.device);
    NOVA_CHECK(s.Frame(2, true, RejectOldThenDraw));
    NOVA_CHECK(s.receipt.frame == s.frame && s.receipt.records == 2 && s.receipt.mount.version == s.current.version);
    NOVA_CHECK(!s.receipt.redrawn && s.receipt.readback == Status::Ok);
    NOVA_CHECK(s.receipt.present == Status::Ok && s.Colors(kRed, kRed));
    NOVA_CHECK(s.Refresh() && StillHeld(s) && s.stats.reclaimed == kBytes);
    NOVA_CHECK(r::Release(s.Assets(), s.leases[GpuFirst]).status == Status::Ok);
    NOVA_CHECK(s.leases[GpuFirst] == r::Lease{});
    NOVA_CHECK(Observe(s, GpuFirst, "released", s.saved.token, complete) && complete);
    s.stage = DrainRed;
    return true;
}
} // namespace

bool Retire(Suite& s) noexcept {
    if (s.stage == Initial) {
        return StartSwitch(s, GpuFirst);
    }
    if (s.stage == ToGreen) {
        return Publish(s, GpuFirst);
    }
    if (s.stage == DrainRed) {
        if (s.stats.deferred || s.stats.pending) {
            return true;
        }
        bool complete = false;
        NOVA_CHECK(Observe(s, GpuFirst, "drained", s.saved.token, complete) && complete);
        NOVA_CHECK(!s.stats.retired && !s.stats.staging && !s.stats.candidate && s.stats.images == 1);
        NOVA_CHECK(s.stats.reclaimed == 2 * kBytes && s.stats.submitted == 5 && s.stats.presented == 5);
        return s.Done();
    }
    NOVA_CHECK(StillHeld(s));
    if (s.stage == HoldRed) {
        NOVA_CHECK(!s.stats.reclaimed && s.stats.retired == kBytes);
        bool complete = false;
        NOVA_CHECK(g::Completed(s.Screen(), s.saved.token, complete) == Status::Ok);
        if (!complete || s.stats.pending) {
            return true;
        }
        NOVA_CHECK(Observe(s, GpuFirst, "completed", s.saved.token, complete) && complete);
        return StartSwitch(s, ReaderFirst);
    }
    if (s.stage == ToRed) {
        NOVA_CHECK(!s.stats.reclaimed && s.stats.retired == kBytes);
        return Publish(s, ReaderFirst);
    }
    NOVA_CHECK(s.stage == DrainGreen);
    return FinishGreen(s);
}
} // namespace check
