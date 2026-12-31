#include "application.hpp"

#include "internal.hpp"

#include <new>

namespace nova::app {
namespace {
namespace r = resources;
namespace g = graphics;

Status Services(void* context, RuntimeToken runtime, Stage stage) noexcept {
    State& state = *static_cast<State*>(context);
    if (stage == Stage::Start) {
        const Status assets = r::ResourceService(&state.assets, runtime, stage, state.ownsAssets);
        if (assets != Status::Ok) {
            return assets;
        }
        return world::WorldService(&state.worlds, runtime, stage, state.ownsWorlds);
    }
    // World readers must be returned before their source can finish draining.
    // Cancel both services even during a partial start.
    const Status scene =
        state.ownsWorlds ? world::WorldService(&state.worlds, runtime, stage, state.ownsWorlds) : Status::Ok;
    const Status assets =
        state.ownsAssets ? r::ResourceService(&state.assets, runtime, stage, state.ownsAssets) : Status::Ok;
    if (scene != Status::Ok && scene != Status::Pending) {
        return scene;
    }
    return assets == Status::Ok ? scene : assets;
}

Status Initialize(State& state, const Config& config) noexcept {
    if (!config.abi || config.target == r::Target::None || config.profile == r::Profile::None) {
        return Status::Invalid;
    }
    const Status primary = Prepare(state.deliveries[0], config, config.packages[0]);
    if (primary != Status::Ok) {
        return primary;
    }
    const Package& package = config.packages[1];
    if (package.directory || package.compatibility || package.delivery) {
        const Status prepared = Prepare(state.deliveries[1], config, package);
        if (prepared != Status::Ok) {
            return prepared;
        }
        const r::MountInput& initial = state.deliveries[0].mount;
        const r::MountInput& alternate = state.deliveries[1].mount;
        if (initial.compatibility != alternate.compatibility || initial.delivery == alternate.delivery) {
            return Status::Incompatible;
        }
    }
    state.texture = project::Texture();
    state.assets.supports = project::Supports;
    state.worlds.resources = r::WorldResources(state.assets);
    state.graphics.surface = config.surface;
    return Status::Ok;
}

Status StartContent(State& state) noexcept {
    r::Store& assets = *state.assets.store;
    r::MountInfo current{};
    Status result = r::Mount(assets, state.deliveries[0].mount, current).status;
    if (result == Status::Ok) {
        result = r::EnableChanges(assets).status;
    }
    if (result == Status::Ok) {
        result = r::IncludeWorlds(assets, state.worlds).status;
    }
    if (result == Status::Ok) {
        result = r::Track(assets, {state.texture}, state.batch).status;
    }
    if (result != Status::Ok) {
        return result;
    }
    state.textureCount = 1;
    return g::Open(assets, state.graphics);
}

Status TrackProjectTextures(State& state) noexcept {
    const project::Game& game = state.game;
    if (!game.textureCount) {
        return Status::Ok; // Legacy project::Texture() only.
    }
    if (game.textureCount > project::kMaxTextures) {
        return Status::Capacity;
    }
    if (game.textures[0] != state.texture) {
        return Status::Incompatible;
    }
    // Track each key before the first pump. No frame can observe a partial
    // table. Stop owns every successfully tracked slot even if a later one fails.
    for (uint32_t slot = 1; slot < game.textureCount; ++slot) {
        const r::Key& key = game.textures[slot];
        const Status status = r::Track(*state.assets.store, {key}, state.extraBatches[slot - 1]).status;
        if (status != Status::Ok) {
            return status;
        }
        state.extraTextures[slot - 1] = key;
        ++state.textureCount;
    }
    return Status::Ok;
}

void Record(State& state, Status result) noexcept {
    if (state.stopError == Status::Ok && result != Status::Pending) {
        state.stopError = result;
    }
}

Status Finish(Application& app, State& state) noexcept {
    if (state.ownsAssets || state.ownsWorlds || state.assets.store || state.worlds.store || state.graphics.display ||
        state.game.session.registration) {
        return Status::Conflict;
    }
    app.finalGame = state.game;
    app.sourceReferences = uint64_t{state.deliveries[0].references} + state.deliveries[1].references;
    if (app.sourceReferences || state.deliveries[0].releaseError || state.deliveries[1].releaseError) {
        Record(state, Status::Failed);
    }
    const Status released = Release(app.runtime);
    if (released != Status::Ok) {
        return released;
    }
    const Status result = state.stopError;
    delete app.state;
    app.state = nullptr;
    app.runtime = {};
    app.surface = {};
    app.display = nullptr;
    return result;
}

Status UpdateSurface(Application& app, const g::Surface& surface, bool recover) noexcept {
    if (!app.state || !app.state->ready || !app.display || app.display != app.state->graphics.display) {
        return Status::Unavailable;
    }
    RuntimeInfo info{};
    const Status queried = QueryRuntime(app.runtime, info);
    if (queried != Status::Ok || info.state != RuntimeState::Ready) {
        return queried == Status::Ok ? Status::Unavailable : queried;
    }
    const Status result = recover ? g::Recover(*app.display, surface) : g::Resize(*app.display, surface);
    if (result == Status::Ok) {
        app.surface = app.state->graphics.surface;
        if (recover) {
            app.state->warming = true;
            // The old device may have invalidated an in-flight upload.
            // Reconcile the last game intent with the active mount once.
            app.state->retryAfterLoss = true;
        }
    }
    return result;
}
} // namespace

Status Open(Application& app, const Config& config) noexcept {
    if (app.state || app.runtime != RuntimeToken{} || app.display) {
        return Status::Conflict;
    }
    app.finalGame = {};
    app.sourceReferences = 0;
    State* state = new (std::nothrow) State{};
    if (!state) {
        return Status::Capacity;
    }
    Status result = Initialize(*state, config);
    if (result == Status::Ok) {
        const RuntimeConfig runtime{state, Services};
        result = CreateRuntime(kRuntimeVersion, sizeof(runtime), &runtime, app.runtime);
    }
    if (result != Status::Ok) {
        delete state;
        return result;
    }
    app.state = state;
    result = Start(app.runtime);
    if (result == Status::Ok) {
        result = StartContent(*state);
    }
    if (result == Status::Ok) {
        app.display = state->graphics.display;
        app.surface = state->graphics.surface;
        result = project::Attach(state->game, app.runtime, config.game);
    }
    if (result == Status::Ok) {
        result = TrackProjectTextures(*state);
    }
    state->ready = result == Status::Ok;
    return result;
}

Status Resize(Application& app, const graphics::Surface& surface) noexcept {
    return UpdateSurface(app, surface, false);
}

Status Recover(Application& app, const graphics::Surface& surface) noexcept {
    return UpdateSurface(app, surface, true);
}

Status Stop(Application& app) noexcept {
    if (!app.state) {
        return Status::Ok;
    }
    RuntimeInfo info{};
    const Status queried = QueryRuntime(app.runtime, info);
    if (queried != Status::Ok || info.state == RuntimeState::InFrame) {
        return queried == Status::Ok ? Status::Conflict : queried;
    }
    State& state = *app.state;
    state.ready = false;
    // Quiesce normally settles the last pending SDK request immediately.
    // If the Runtime is already stopping it owns cancellation. Keep the
    // registration rooted while the pump drains that request.
    if (state.game.session.registration) {
        const Status detached = project::Stop(state.game);
        Record(state, detached);
        if (state.game.session.registration && detached != Status::Pending) {
            return detached == Status::Ok ? Status::Conflict : detached;
        }
    }
    if (!state.stopping) {
        // A Runtime already stopping owns the batch readers via StopChanges.
        if (info.state == RuntimeState::Ready) {
            for (uint32_t n = state.textureCount; n; --n) {
                r::Batch& batch = n == 1 ? state.batch : state.extraBatches[n - 2];
                if (batch.serial) {
                    Record(state, r::Untrack(*state.assets.store, batch).status);
                }
            }
        }
        const Status requested = RequestStop(app.runtime);
        if (requested != Status::Ok) {
            return requested;
        }
        state.stopping = true;
    }
    if (info.state != RuntimeState::Stopped) {
        const Status pumped = Pump(app.runtime);
        Record(state, pumped);
        app.display = state.graphics.display;
        const Status checked = QueryRuntime(app.runtime, info);
        if (checked != Status::Ok) {
            return checked;
        }
    }
    if (info.state != RuntimeState::Stopped || state.game.session.registration) {
        return Status::Pending;
    }
    Record(state, info.cleanupError);
    return Finish(app, state);
}
} // namespace nova::app
