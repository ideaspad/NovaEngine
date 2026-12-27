#include "application.hpp"

#include "internal.hpp"

#include <string.h>

namespace nova::app {
namespace {
namespace g = graphics;
namespace r = resources;
namespace w = world;

struct Work {
    State& state;
    Frame& frame;
    g::Pixels pixels{};
    r::MountInfo mount{};
    InputEdge edges[kInputCapacity]{};
};

void Collect(void* context, const InputEdge& edge) noexcept {
    Work& work = *static_cast<Work*>(context);
    // RouteInput can deliver at most kInputCapacity edges in a single dispatch.
    work.edges[work.frame.edges++] = edge;
}

Status Select(Work& work, FrameToken token) noexcept {
    State& state = work.state;
    r::Store& assets = *state.assets.store;
    const Status mounted = r::FrameMount(assets, token, work.mount).status;
    if (mounted != Status::Ok) {
        return mounted;
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (work.mount.delivery == state.deliveries[i].mount.delivery) {
            work.frame.outfit = i;
            return Status::Ok;
        }
    }
    return Status::Stale;
}

Status Play(void* context, const FrameView& view) noexcept {
    Work& work = *static_cast<Work*>(context);
    Frame& frame = work.frame;
    frame.elapsedNs = view.elapsedNs;
    frame.nowNs = view.monotonicNs;
    Status result = Select(work, view.token);
    if (result != Status::Ok) {
        return result;
    }
    result = RouteInput(view.token, {&work, nullptr, Collect});
    if (result != Status::Ok) {
        return result;
    }
    project::FrameInput input{work.edges, frame.edges, {}, frame.outfit};
    result = QueryInput(view.token.runtime, input.state);
    if (result != Status::Ok) {
        return result;
    }
    project::FrameOutput output{};
    result = project::Play(work.state.game, view, input, output);
    if (result != Status::Ok) {
        return result;
    }
    const r::Key& texture = work.state.texture;
    if (output.outfit >= 2 || output.alpha > 255 || output.guid != texture.guid || output.localId != texture.localId) {
        return Status::Invalid;
    }
    frame.desired = output.outfit;
    frame.alpha = output.alpha;
    return Status::Ok;
}

Status Draw(Work& work, FrameToken token, const r::Lease& lease) noexcept {
    State& state = work.state;
    const g::Surface& surface = state.graphics.surface;
    if (lease.key != state.texture || lease.version != work.mount.version || lease.version.runtime != token.runtime) {
        return Status::Stale;
    }
    const float width = static_cast<float>(surface.width);
    const float height = static_cast<float>(surface.height);
    const float side = (width < height ? width : height) * 0.5f;
    w::DirectDraw draw{};
    draw.transform = {side, 0, (width - side) * 0.5f, 0, side, (height - side) * 0.5f};
    draw.style.rgba = 0xffffff00u | work.frame.alpha;
    draw.texture.key = {lease.key.guid, lease.key.localId, lease.key.hasLocalId, lease.key.variant};
    draw.texture.lease = lease.serial;
    w::Version& version = draw.texture.version;
    version.runtime = lease.version.runtime;
    version.mount = lease.version.mount;
    version.device = lease.version.device;
    memcpy(version.revision, lease.version.revision.bytes, sizeof(version.revision));

    w::DrawSpan span{};
    span.direct = &draw;
    span.count = 1;
    const w::DrawView view{1, surface.target, surface.generation, 0, &span, 1};
    if (state.submission == UINT64_MAX) {
        return Status::Capacity;
    }
    w::DrawRequest request{token, {}, version, ++state.submission, &view, 1};
    memcpy(request.buildId, work.mount.buildId.bytes, sizeof(request.buildId));
    const g::BatchItem item{0, 0, 0, state.batch};
    const g::Output output{nullptr, 0, &item, 1, work.pixels};
    return g::Draw(*state.graphics.display, *state.worlds.store, token, request, output, work.frame.receipt);
}

Status Submit(void* context, FrameToken token) noexcept {
    Work& work = *static_cast<Work*>(context);
    r::Store& assets = *work.state.assets.store;
    r::Lease lease{};
    const Status acquired = r::AcquireBatch(assets, work.state.batch, lease).status;
    if (acquired != Status::Ok) {
        return acquired;
    }
    const Status drawn = Draw(work, token, lease);
    const Status released = r::Release(assets, lease).status;
    // The game already ran. Never request a replay for temporary GPU pressure.
    if (drawn == Status::Pending) {
        return Status::Unavailable;
    }
    return drawn == Status::Ok ? released : drawn;
}

// The project reports desired state. Only a completed publication changes
// the visible outfit. A second intent may cancel a still-pending candidate.
Status UpdateContent(Work& work) noexcept {
    State& state = work.state;
    r::Store& assets = *state.assets.store;
    Frame& frame = work.frame;
    const bool retry = state.retryAfterLoss;
    state.retryAfterLoss = false;
    if (state.change.serial) {
        const Status inspected = r::InspectChange(assets, state.change, frame.change).status;
        if (inspected != Status::Ok) {
            return inspected;
        }
        const r::Phase phase = frame.change.phase;
        const bool pending =
            phase != r::Phase::Rejected && phase != r::Phase::Published && phase != r::Phase::Cancelled;
        if (pending && frame.desired == state.requested) {
            return Status::Ok;
        }
        if (pending) {
            const Status cancelled = r::CancelChange(assets, state.change).status;
            if (cancelled != Status::Ok) {
                return cancelled;
            }
            const Status checked = r::InspectChange(assets, state.change, frame.change).status;
            if (checked != Status::Ok) {
                return checked;
            }
        }
    }
    if (frame.desired == state.requested && !retry) {
        return Status::Ok;
    }
    state.requested = frame.desired;
    if (frame.desired == frame.outfit) {
        return Status::Ok;
    }
    r::Change ticket{};
    const r::Result queued = r::QueueChange(assets, work.mount.version, state.deliveries[frame.desired].mount, ticket);
    if (queued.status != Status::Ok) {
        state.change = {};
        frame.change = {{}, r::Phase::Rejected, queued, work.mount.version};
        return Status::Ok;
    }
    state.change = ticket;
    return r::InspectChange(assets, ticket, frame.change).status;
}

Status PrepareFrame(Application& app, g::Pixels pixels, Frame& frame) noexcept {
    if (!app.state || !app.state->ready || !app.display || app.display != app.state->graphics.display) {
        return Status::Unavailable;
    }
    if (!pixels.rgba && pixels.bytes) {
        return Status::Invalid;
    }
    const g::Surface& surface = app.state->graphics.surface;
    if (pixels.rgba && pixels.bytes / 4 < uint64_t{surface.width} * surface.height) {
        return Status::Capacity;
    }
    // A game error or an external RequestStop can put the Runtime into
    // Stopping. Pump would then be allowed to destroy this display.
    RuntimeInfo info{};
    const Status queried = QueryRuntime(app.runtime, info);
    if (queried != Status::Ok || info.state != RuntimeState::Ready) {
        return queried == Status::Ok ? Status::Unavailable : queried;
    }
    const Status pumped = Pump(app.runtime);
    if (pumped != Status::Ok && pumped != Status::Pending) {
        return pumped;
    }
    const Status inspected = g::Inspect(*app.display, frame.gpu);
    if (inspected != Status::Ok) {
        return inspected;
    }
    if (frame.gpu.state != g::State::Ready) {
        return Status::Unavailable;
    }
    if (app.state->warming) {
        if (frame.gpu.lastError != Status::Ok) {
            return frame.gpu.lastError;
        }
        if (frame.gpu.staging || frame.gpu.pending) {
            return Status::Pending;
        }
        app.state->warming = false;
    }
    return Status::Ok;
}

Status Validate(Work& work, FrameToken token) noexcept {
    State& state = work.state;
    Frame& frame = work.frame;
    const g::Surface& surface = state.graphics.surface;
    const g::Receipt& receipt = frame.receipt;
    if (receipt.frame != token || receipt.submission != state.submission ||
        receipt.mount.version != work.mount.version || receipt.mount.delivery != work.mount.delivery ||
        receipt.target != surface.target || receipt.targetGeneration != surface.generation ||
        receipt.width != surface.width || receipt.height != surface.height || receipt.token.runtime != token.runtime ||
        receipt.token.device != frame.gpu.device || frame.gpu.state != g::State::Ready) {
        return Status::Stale;
    }
    const Status first = g::First(*state.graphics.display, state.batch, state.texture, frame.first);
    if (first != Status::Ok) {
        return first;
    }
    if (receipt.present != Status::Ok) {
        return receipt.present;
    }
    return work.pixels.rgba ? receipt.readback : Status::Ok;
}
} // namespace

Status Tick(Application& app, uint64_t monotonicNs, graphics::Pixels pixels, Frame& out) noexcept {
    out = {};
    const Status ready = PrepareFrame(app, pixels, out);
    if (ready != Status::Ok) {
        return ready;
    }
    FrameToken token{};
    const Status opened = BeginFrame(app.runtime, {monotonicNs}, token);
    if (opened != Status::Ok) {
        return opened;
    }
    State& state = *app.state;
    Work work{state, out, pixels};
    const Status played = DispatchFrame(app.runtime, token, {&work, Play, Submit});
    const Status closed = EndFrame(app.runtime, token, out.report);
    out.game = state.game;
    out.game.table = {};
    const Status inspected = g::Inspect(*app.display, out.gpu);
    if (played != Status::Ok || closed != Status::Ok || inspected != Status::Ok) {
        return played != Status::Ok ? played : (closed != Status::Ok ? closed : inspected);
    }
    const Status changed = UpdateContent(work);
    if (changed != Status::Ok) {
        return changed;
    }
    const Status measured = r::Inspect(*state.assets.store, out.cpu).status;
    if (measured != Status::Ok) {
        return measured;
    }
    const Status result = Validate(work, token);
    return result == Status::Pending ? Status::Unavailable : result;
}
} // namespace nova::app
