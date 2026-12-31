#include "application.hpp"

#include "internal.hpp"

#include <float.h>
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
    project::FrameOutput output{};
    // Distinct slots in first-use order. A frame can omit the default slot.
    uint32_t slots[project::kMaxTextures]{};
    uint32_t slotCount = 0;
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
    for (uint32_t i = 0; i < state.DeliveryCount(); ++i) {
        if (work.mount.delivery == state.deliveries[i].mount.delivery) {
            work.frame.outfit = i;
            return Status::Ok;
        }
    }
    return Status::Stale;
}

bool Finite(float value) noexcept {
    return value >= -FLT_MAX && value <= FLT_MAX;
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
    input.width = work.state.graphics.surface.width;
    input.height = work.state.graphics.surface.height;
    result = QueryInput(view.token.runtime, input.state);
    if (result != Status::Ok) {
        return result;
    }
    project::FrameOutput& output = work.output;
    result = project::Play(work.state.game, view, input, output);
    if (result != Status::Ok) {
        return result;
    }
    State& state = work.state;
    const r::Key& texture = state.texture;
    if (output.outfit >= 2 || output.alpha > 255 || output.guid != texture.guid ||
        output.localId != texture.localId || output.count > project::kMaxSprites ||
        !state.textureCount || state.textureCount > project::kMaxTextures) {
        return Status::Invalid;
    }
    bool used[project::kMaxTextures]{};
    for (uint32_t i = 0; i < output.count; ++i) {
        const project::Sprite& sprite = output.sprites[i];
        if (sprite.texture >= state.textureCount || !Finite(sprite.m00) || !Finite(sprite.m01) ||
            !Finite(sprite.x) || !Finite(sprite.m10) || !Finite(sprite.m11) || !Finite(sprite.y)) {
            return Status::Invalid;
        }
        if (!used[sprite.texture]) {
            used[sprite.texture] = true;
            work.slots[work.slotCount++] = sprite.texture;
        }
    }
    if (!output.count) {
        work.slots[work.slotCount++] = 0;
    }
    frame.desired = output.outfit;
    frame.alpha = output.alpha;
    return SyncWorldObjects(*state.worlds.store, state.objects, output);
}

Status Draw(Work& work, FrameToken token, const r::Lease* leases) noexcept {
    State& state = work.state;
    const g::Surface& surface = state.graphics.surface;
    if (state.submission == UINT64_MAX) {
        return Status::Capacity;
    }
    const r::Version& mounted = work.mount.version;
    w::Version version{};
    version.runtime = mounted.runtime;
    version.mount = mounted.mount;
    version.device = mounted.device;
    memcpy(version.revision, mounted.revision.bytes, sizeof(version.revision));

    // Keep painter order even across repeated switches between the same two textures.
    w::DirectDraw draws[project::kMaxSprites]{};
    g::BatchItem batches[project::kMaxSprites]{};
    const uint32_t count = work.output.count ? work.output.count : 1;
    for (uint32_t i = 0; i < count; ++i) {
        w::DirectDraw& draw = draws[i];
        uint32_t slot = 0;
        if (work.output.count) {
            const auto& sprite = work.output.sprites[i];
            slot = sprite.texture;
            draw.transform = {sprite.m00, sprite.m01, sprite.x, sprite.m10, sprite.m11, sprite.y};
            draw.style.rgba = sprite.rgba;
            draw.style.tag = sprite.tag;
        } else {
            // Legacy outfit projects omit commands and retain their centered quad.
            const float width = static_cast<float>(surface.width);
            const float height = static_cast<float>(surface.height);
            const float side = (width < height ? width : height) * 0.5f;
            draw.transform = {side, 0, (width - side) * 0.5f, 0, side, (height - side) * 0.5f};
            draw.style.rgba = 0xffffff00u | work.frame.alpha;
        }
        const r::Lease& lease = leases[slot];
        draw.texture.key = {lease.key.guid, lease.key.localId, lease.key.hasLocalId, lease.key.variant};
        draw.texture.lease = lease.serial;
        draw.texture.version = version;
        batches[i] = {0, 0, i, state.BatchAt(slot)};
    }
    w::DrawSpan span{};
    span.direct = draws;
    span.count = count;
    const w::DrawView view{1, surface.target, surface.generation, 0, &span, 1};
    w::DrawRequest request{token, {}, version, ++state.submission, &view, 1};
    memcpy(request.buildId, work.mount.buildId.bytes, sizeof(request.buildId));
    const g::Output output{nullptr, 0, batches, count, work.pixels};
    return g::Draw(*state.graphics.display, *state.worlds.store, token, request, output, work.frame.receipt);
}

Status Submit(void* context, FrameToken token) noexcept {
    Work& work = *static_cast<Work*>(context);
    State& state = work.state;
    r::Store& assets = *state.assets.store;
    r::Lease leases[project::kMaxTextures]{};
    uint32_t held = 0;
    Status result = Status::Ok;
    // Track follows publications. Borrow anew every frame, and keep every
    // reader alive through Draw even when the same slot is sampled repeatedly.
    while (held < work.slotCount) {
        const uint32_t slot = work.slots[held];
        r::Lease& lease = leases[slot];
        result = r::AcquireBatch(assets, state.BatchAt(slot), lease).status;
        if (result != Status::Ok) {
            break;
        }
        ++held;
        if (lease.key != state.Texture(slot) || lease.version != work.mount.version ||
            lease.version.runtime != token.runtime) {
            result = Status::Stale;
            break;
        }
    }
    if (result == Status::Ok) {
        result = Draw(work, token, leases);
    }
    while (held) {
        const Status released = r::Release(assets, leases[work.slots[--held]]).status;
        if (result == Status::Ok) {
            result = released;
        }
    }
    // The game already ran. Never request a replay for temporary GPU pressure.
    return result == Status::Pending ? Status::Unavailable : result;
}

bool Pending(r::Phase phase) noexcept {
    return phase != r::Phase::None && phase != r::Phase::Rejected && phase != r::Phase::Published &&
           phase != r::Phase::Cancelled;
}

void Backoff(State& state, uint64_t nowNs) noexcept {
    constexpr uint64_t kInitialDelayNs = 125000000;
    constexpr uint64_t kMaxDelayNs = 2000000000;
    state.rejectedNs = nowNs;
    if (!state.retryDelayNs) {
        state.retryDelayNs = kInitialDelayNs;
    } else if (state.retryDelayNs < kMaxDelayNs) {
        state.retryDelayNs *= 2;
    }
}

bool RetryDue(const State& state, uint64_t nowNs) noexcept {
    const r::Result& result = state.revision.result;
    if (result.fault == r::Fault::Missing && state.deliveries[state.requested].mount.target == r::Target::Web) {
        return state.retryRequested;
    }
    // Immutable invalid bytes and incompatible versions require a new intent.
    const bool transient = result.fault == r::Fault::Missing || result.fault == r::Fault::Source ||
                           result.fault == r::Fault::Held || result.status == Status::Capacity;
    return state.retryRequested || state.retryAfterLoss ||
           (transient && nowNs >= state.rejectedNs && nowNs - state.rejectedNs >= state.retryDelayNs);
}
} // namespace

Status RetryContent(Application& app, uint64_t serial) noexcept {
    if (!app.state || !app.state->ready) {
        return Status::Unavailable;
    }
    RuntimeInfo info{};
    const Status queried = QueryRuntime(app.runtime, info);
    if (queried != Status::Ok || info.state != RuntimeState::Ready) {
        return queried == Status::Ok ? Status::Conflict : queried;
    }
    State& state = *app.state;
    const r::Revision& revision = state.revision;
    if (!serial || serial != revision.ticket.serial || revision.ticket.runtime != app.runtime ||
        revision.phase != r::Phase::Rejected || revision.result.fault != r::Fault::Missing || !state.retryDelayNs) {
        return Status::Stale;
    }
    if (state.retryRequested) {
        return Status::Conflict;
    }
    state.retryRequested = true;
    return Status::Ok;
}

// Preserve terminal receipts while idle and during backoff. A pending candidate
// owns its ticket until publication, rejection or explicit cancellation.
Status UpdateContent(State& state, Frame& frame, const r::MountInfo& mount) noexcept {
    if (frame.outfit >= state.DeliveryCount() || frame.desired >= 2) {
        return Status::Invalid;
    }
    if (frame.desired >= state.DeliveryCount()) {
        // An unconfigured slot cannot be repaired by downloading a file.
        // Reject only the switch, without creating a candidate or retry timer.
        frame.change = {{}, r::Phase::Rejected, {Status::Unsupported, r::Fault::Version}, mount.version};
        return Status::Ok;
    }
    r::Store& assets = *state.assets.store;
    r::Revision& revision = state.revision;
    if (Pending(revision.phase)) {
        const Status inspected = r::InspectChange(assets, revision.ticket, revision).status;
        if (inspected != Status::Ok) {
            return inspected;
        }
        if (Pending(revision.phase) && frame.desired != state.requested) {
            const Status cancelled = r::CancelChange(assets, revision.ticket).status;
            if (cancelled != Status::Ok) {
                return cancelled;
            }
            const Status checked = r::InspectChange(assets, revision.ticket, revision).status;
            if (checked != Status::Ok) {
                return checked;
            }
        }
        frame.change = revision;
        if (Pending(revision.phase)) {
            return Status::Ok;
        }
        if (revision.phase == r::Phase::Rejected && frame.desired != frame.outfit) {
            Backoff(state, frame.nowNs);
        } else {
            state.retryDelayNs = 0;
            state.retryAfterLoss = false;
        }
        // Expose the terminal result even when the game reverses its intent
        // in the exact frame in which a new delivery becomes visible.
        return Status::Ok;
    }

    frame.change = revision;
    if (frame.desired == frame.outfit) {
        state.retryDelayNs = 0;
        state.retryRequested = false;
        state.retryAfterLoss = false;
        return Status::Ok;
    }
    if (state.retryDelayNs && !RetryDue(state, frame.nowNs)) {
        return Status::Ok;
    }
    state.retryAfterLoss = false;
    state.retryRequested = false;
    state.requested = frame.desired;
    r::Change ticket{};
    const r::Result queued = r::QueueChange(assets, mount.version, state.deliveries[frame.desired].mount, ticket);
    if (queued.status != Status::Ok) {
        revision = {{}, r::Phase::Rejected, queued, mount.version};
        Backoff(state, frame.nowNs);
        frame.change = revision;
        return Status::Ok;
    }
    revision = {ticket, r::Phase::Directory, {Status::Pending}, mount.version};
    const Status inspected = r::InspectChange(assets, ticket, revision).status;
    frame.change = revision;
    return inspected;
}

namespace {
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
#if defined(NOVA_ANDROID_BACKEND_VULKAN) && NOVA_ANDROID_BACKEND_VULKAN
    // Leave queued input and simulation time untouched until a drawable is ready.
    return g::PrepareTarget(*app.display);
#else
    return Status::Ok;
#endif
}

Status Validate(Work& work, FrameToken token) noexcept {
    State& state = work.state;
    Frame& frame = work.frame;
    const g::Surface& surface = state.graphics.surface;
    const g::Receipt& receipt = frame.receipt;
    if (receipt.frame != token || receipt.submission != state.submission ||
        receipt.mount.version != work.mount.version || receipt.mount.delivery != work.mount.delivery ||
        receipt.target != surface.target || receipt.targetGeneration != surface.generation ||
        receipt.records != (work.output.count ? work.output.count : 1) || receipt.width != surface.width ||
        receipt.height != surface.height || receipt.token.runtime != token.runtime ||
        receipt.token.device != frame.gpu.device || frame.gpu.state != g::State::Ready) {
        return Status::Stale;
    }
    for (uint32_t i = 0; i < work.slotCount; ++i) {
        const uint32_t slot = work.slots[i];
        FrameToken first{};
        const Status found = g::First(*state.graphics.display, state.BatchAt(slot), state.Texture(slot), first);
        if (found != Status::Ok) {
            return found;
        }
        if (first.runtime != token.runtime || !first.frameId || first.frameId > token.frameId) {
            return Status::Stale;
        }
        if (!i) {
            frame.first = first;
        }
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
    const Status changed = UpdateContent(state, out, work.mount);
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
