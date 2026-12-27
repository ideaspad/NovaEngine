#include "app.hpp"
#include <stdio.h>
#include <string.h>
#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <emscripten/emscripten.h>
#endif

namespace sample_app {
namespace {
using U64 = unsigned long long;
#if defined(_WIN32)
constexpr auto kTarget = r::Target::Windows;
FILE* Log() noexcept {
    return stderr;
}
#else
constexpr auto kTarget = r::Target::Web;
FILE* Log() noexcept {
    return stdout;
}
#endif

uint64_t Now() noexcept {
#if defined(_WIN32)
    LARGE_INTEGER ticks{};
    LARGE_INTEGER frequency{};
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&ticks) || frequency.QuadPart <= 0) {
        return 0;
    }
    const auto whole = uint64_t(ticks.QuadPart);
    const auto hz = uint64_t(frequency.QuadPart);
    return (whole / hz) * 1000000000ull + ((whole % hz) * 1000000000ull) / hz;
#else
    return static_cast<uint64_t>(emscripten_get_now() * 1000000.0);
#endif
}

bool Progress(Status status) noexcept {
    return status == Status::Ok || status == Status::Pending;
}

Status Service(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
    auto& app = *static_cast<App*>(context);
    if (stage == nova::Stage::Start) {
        const Status ready = r::ResourceService(&app.resources, token, stage, app.ownsResources);
        return ready == Status::Ok ? w::WorldService(&app.worlds, token, stage, app.ownsWorlds) : ready;
    }
    const Status world = app.ownsWorlds ? w::WorldService(&app.worlds, token, stage, app.ownsWorlds) : Status::Ok;
    const Status store =
        app.ownsResources ? r::ResourceService(&app.resources, token, stage, app.ownsResources) : Status::Ok;
    return world == Status::Ok ? store : world;
}

#if defined(NOVA_GRAPHICS_TRACE)
bool ParseRun(const char* value, uint64_t& run) noexcept {
    if (!value || strlen(value) != 16) {
        return false;
    }
    uint64_t number = 0;
    for (uint32_t i = 0; i < 16; ++i) {
        const char c = value[i];
        if (c >= '0' && c <= '9') {
            number = number * 16 + uint32_t(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            number = number * 16 + uint32_t(c - 'a' + 10);
        } else {
            return false;
        }
    }
    run = number;
    return run != 0;
}

struct Candidate {
    r::ServiceConfig service{};
    bool owned = false;
    static Status Lifecycle(void* context, nova::RuntimeToken token, nova::Stage stage) noexcept {
        auto& candidate = *static_cast<Candidate*>(context);
        return r::ResourceService(&candidate.service, token, stage, candidate.owned);
    }
};

// Validate the host-provided immutable delivery in an independent CPU store.
// A controller cannot choose a path or supply the authority for its own map.
bool Authorize(App& app) noexcept {
    Candidate candidate{};
    candidate.service.supports = sample::Supports;
    const nova::RuntimeConfig options{&candidate, Candidate::Lifecycle};
    nova::RuntimeToken token{};
    if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(options), &options, token) != Status::Ok) {
        return false;
    }
    r::MountInfo next{};
    const auto& base = app.current;
#if defined(NOVA_TRACE_UPDATES)
    const bool content = app.update.enabled;
#else
    constexpr bool content = false;
#endif
    bool ok = nova::Start(token) == Status::Ok && candidate.service.store &&
              r::Mount(*candidate.service.store, app.inputs[1], next).status == Status::Ok &&
              next.buildId == base.buildId &&
              (content ? (next.version.revision != base.version.revision && next.entries == base.entries &&
                          (base.entries == 3 || base.entries == 5))
                       : next.version.revision == base.version.revision) &&
              next.compatibility == base.compatibility && next.abi == base.abi && next.target == base.target &&
              next.profile == base.profile && next.delivery != base.delivery && next.sourceMap != base.sourceMap &&
              next.sourceMap != r::Digest{} && base.sourceMap != r::Digest{};
    const Status stop = nova::RequestStop(token);
    nova::RuntimeInfo info{};
    do {
        const Status pump = nova::Pump(token);
        if (nova::QueryRuntime(token, info) != Status::Ok) {
            return false;
        }
        ok = ok && Progress(pump);
    } while (info.state != nova::RuntimeState::Stopped);
    const Status release = nova::Release(token);
    if (!ok || stop != Status::Ok || release != Status::Ok || candidate.owned || candidate.service.store ||
        info.firstError != Status::Ok || info.cleanupError != Status::Ok || app.files[1].refs.load()) {
        return false;
    }
#if defined(NOVA_TRACE_UPDATES)
    if (content) {
        app.update.catalogs[0] = base;
        app.update.catalogs[1] = next;
        app.scenes.nested = base.entries == 5;
        app.update.layer = app.scenes.nested ? 2u : 1u;
    }
#endif
    app.allowedMap = next.sourceMap;
    return true;
}

bool InProgress(const r::Revision& revision) noexcept {
    return revision.ticket.serial && revision.phase != r::Phase::Published && revision.phase != r::Phase::Rejected &&
           revision.phase != r::Phase::Cancelled;
}

Status Refresh(App& app) noexcept {
    const auto current = r::Current(*app.resources.store, app.current);
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled && current.status == Status::Ok) {
        return SyncUpdate(app);
    }
#endif
    if (current.status != Status::Ok || !app.change.ticket.serial) {
        return current.status;
    }
    return r::InspectChange(*app.resources.store, app.change.ticket, app.change).status;
}

Status Snapshot(void* context, t::Snapshot& out) noexcept {
    auto& app = *static_cast<App*>(context);
    nova::RuntimeInfo info{};
    if (nova::QueryRuntime(app.runtime, info) != Status::Ok || nova::QueryInput(app.runtime, out.input) != Status::Ok) {
        return Status::Stale;
    }
    out.state = app.state;
    if (info.state == nova::RuntimeState::Stopped) {
        out.state = t::State::Stopped;
    } else if (info.stopRequested || app.quitting) {
        out.state = t::State::Stopping;
    }
    // Game can request a stop in the same frame that published a new mount.
    // Read the publication receipt before service cancellation and cleanup.
    if (app.resources.store && info.state != nova::RuntimeState::Stopped) {
        const Status status = Refresh(app);
        if (status != Status::Ok) {
            return status;
        }
    }
    out.current = app.current;
    out.games = app.games;
    out.last = app.report.token;
    out.change = app.change;
    return Status::Ok;
}

Status Move(App& app, const t::Request& request) noexcept {
    if (request.delivery != app.inputs[1].delivery || request.sourceMap != app.allowedMap) {
        return Status::Incompatible;
    }
    if (InProgress(app.change) || app.current.delivery == request.delivery) {
        return Status::Conflict;
    }
    r::Change ticket{};
    const Status result = r::QueueChange(*app.resources.store, app.current.version, app.inputs[1], ticket).status;
    if (result != Status::Ok) {
        return result;
    }
    app.changeOwner = request.session;
    app.change.ticket = ticket;
    return Refresh(app);
}

void ClearLate(App& app) noexcept {
    for (uint32_t i = 0; i < app.lateCount; ++i) {
        app.late[i] = {};
    }
    app.lateCount = 0;
    app.lateOwner = 0;
}

Status Disconnect(App& app, uint64_t owner) noexcept {
    app.hud.Reset();
    ClearLate(app);
    Status status = Status::Ok;
    nova::RuntimeInfo info{};
    if (nova::QueryRuntime(app.runtime, info) != Status::Ok) {
        status = Status::Stale;
    } else if (!info.stopRequested && info.state == nova::RuntimeState::Ready) {
#if defined(NOVA_TRACE_UPDATES)
        if (app.update.enabled) {
            RevokeUpdate(app);
        }
#endif
        if (app.changeOwner == owner) {
            status = Refresh(app);
            if (status == Status::Ok && InProgress(app.change)) {
                status = r::CancelChange(*app.resources.store, app.change.ticket).status;
            }
        }
        if (status == Status::Ok && !app.quitting) {
            app.state = t::State::Running;
        }
    }
    app.changeOwner = 0;
    if (status != Status::Ok) {
        app.Finish(true);
    }
    return status;
}

Status Complete(App& app, uint64_t owner, t::History* history) noexcept {
    if (!app.lateCount) {
        return Status::Ok;
    }
    if (!history || app.lateOwner != owner) {
        return Status::Stale;
    }
    Status result = Status::Ok;
    for (uint32_t i = 0; i < app.lateCount; ++i) {
        const auto& late = app.late[i];
        const Status status = t::Complete(*history, late.key, t::Readback::Ready, late.pixels, kBytes);
        if (status != Status::Ok) {
            result = status;
        }
        fprintf(Log(), "late submission=%llu status=%u\n", U64(late.key.submission), unsigned(status));
    }
    ClearLate(app);
    return result;
}

Status Step(App& app, const t::Request& request, t::History* history, t::Reply& reply) noexcept {
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled && app.update.visible != 2 && request.mode != t::Mode::Plain) {
        return Status::Conflict;
    }
#endif
    if (app.lateCount && request.capture == t::Capture::Delay) {
        return Status::Conflict;
    }
    const uint64_t start = Now();
    if (start < app.previousNs || !start) {
        return Status::Failed;
    }
    app.previousNs = start;
    app.action = &request;
    app.reply = &reply;
    app.history = history;
    const Status result = app.Play(start);
    app.action = nullptr;
    app.reply = nullptr;
    app.history = nullptr;
    const uint64_t end = Now();
    reply.elapsedNs = end >= start ? end - start : 0;
    nova::RuntimeInfo info{};
    if (nova::QueryRuntime(app.runtime, info) != Status::Ok) {
        app.Finish(true);
        return Status::Stale;
    }
    if (info.stopRequested) {
        app.Finish(request.mode != t::Mode::Exit || !app.report.closed || app.report.submitted);
    }
#if defined(NOVA_GRAPHICS_TESTS)
    if (app.testLoss && !app.lostDevice && result == Status::Ok && request.mode == t::Mode::Double &&
        request.capture == t::Capture::Delay && app.lateCount == 2) {
        app.lossStage = 1;
    }
#endif
    return result;
}

Status Execute(void* context, const t::Request& request, t::History* history, t::Reply& reply) noexcept {
    auto& app = *static_cast<App*>(context);
    switch (request.op) {
        case t::Op::Pause:
            app.state = t::State::Paused;
            return Status::Ok;
        case t::Op::Resume:
#if defined(NOVA_TRACE_UPDATES)
            if (app.update.enabled && app.update.visible != 2) {
                return Status::Conflict;
            }
#endif
            app.state = t::State::Running;
            return Status::Ok;
        case t::Op::Focus: {
            const Status status = nova::SetFocus(app.runtime, request.value);
            if (status == Status::Ok && !request.value) {
                app.hud.Reset();
            }
            return status;
        }
        case t::Op::Suspend: {
            const Status status = nova::SetSuspended(app.runtime, request.value);
            if (status == Status::Ok && request.value) {
                app.hud.Reset();
            }
            return status;
        }
        case t::Op::Step:
            return Step(app, request, history, reply);
        case t::Op::Move:
#if defined(NOVA_TRACE_UPDATES)
            if (app.update.enabled) {
                return Status::Conflict;
            }
#endif
            return Move(app, request);
        case t::Op::Pump: {
            const Status status = nova::Pump(app.runtime);
            return Progress(status) ? Complete(app, request.session, history) : status;
        }
        case t::Op::Detach:
            return Disconnect(app, request.session);
        case t::Op::Stop:
            app.Finish();
            return Status::Ok;
        default:
            return Status::Invalid;
    }
}
#endif

#if defined(NOVA_GRAPHICS_TESTS)
// The browser must return to RAF between loss notification and restoration.
// Do not run game code or service commands on the in-between generations.
bool Loss(App& app) noexcept {
    if (++app.lossTicks > 600) {
        return false;
    }
    auto& display = *app.config.display;
    if (app.lossStage == 1) {
        app.lostDevice = app.receipt.token.device;
        app.lossStage = 2;
        return app.stats.device == app.lostDevice && app.lostDevice && LoseDevice(app) == Status::Ok;
    }
    if (app.lossStage == 2) {
        if (app.stats.state != g::State::Lost) {
            return true;
        }
        t::DeviceLost(*app.channel, app.lostDevice);
        app.lossStage = 3;
        return true;
    }
    const Status restored = RestoreSurface(app);
    if (restored == Status::Pending) {
        return true;
    }
    const auto before = app.stats;
    if (restored != Status::Ok || g::Recover(display, app.config.surface) != Status::Ok ||
        g::Inspect(display, app.stats) != Status::Ok || app.stats.state != g::State::Ready ||
        app.stats.adapterVendor != before.adapterVendor || app.stats.adapterDevice != before.adapterDevice ||
        app.stats.device <= app.lostDevice) {
        return false;
    }
    fprintf(Log(), "recoveredAdapter vendor=0x%04x device=0x%04x old=%llu new=%llu games=%llu\n",
            app.stats.adapterVendor, app.stats.adapterDevice, U64(app.lostDevice), U64(app.stats.device),
            U64(app.games));
    app.lossStage = 0;
    return true;
}
#endif

bool Initialize(App& app) noexcept {
    app.started = nova::Start(app.runtime) == Status::Ok;
    if (!app.started || !app.resources.store || !app.worlds.store) {
        return false;
    }
    auto& store = *app.resources.store;
    if (r::Mount(store, app.inputs[0], app.current).status != Status::Ok) {
        return false;
    }
#if defined(NOVA_GRAPHICS_TRACE)
    if (!Authorize(app)) {
        return false;
    }
#endif
    if (r::EnableChanges(store).status != Status::Ok || r::IncludeWorlds(store, app.worlds).status != Status::Ok ||
        g::Open(store, app.config) != Status::Ok || !app.config.display ||
        g::Inspect(*app.config.display, app.stats) != Status::Ok || app.stats.state != g::State::Ready) {
        return false;
    }
    fprintf(Log(), "adapter vendor=0x%04x device=0x%04x\n", app.stats.adapterVendor, app.stats.adapterDevice);
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled) {
        app.update.gate.device = app.stats.device;
        app.opened = app.scenes.OpenUpdate(store, *app.worlds.store);
    } else
#endif
    {
        app.opened = app.scenes.Open(store, *app.worlds.store);
    }
    if (!app.opened || r::Track(store, {kBlade, {}}, app.batch).status != Status::Ok ||
        nova::SetFocus(app.runtime, true) != Status::Ok) {
        return false;
    }
#if defined(NOVA_GRAPHICS_TRACE)
    const t::Host host{app.run, app.runtime, app.control, {8, 256, kBytes}, &app, Snapshot, Execute};
    return t::Start(host, app.channel) == Status::Ok;
#else
    return true;
#endif
}

bool Advance(App& app) noexcept {
    if (!Progress(nova::Pump(app.runtime)) || g::Inspect(*app.config.display, app.stats) != Status::Ok) {
        return false;
    }
#if defined(NOVA_GRAPHICS_TESTS)
    if (app.lossStage) {
        return Loss(app);
    }
#endif
#if defined(NOVA_GRAPHICS_TRACE)
    nova::InputState input{};
    if (nova::QueryInput(app.runtime, input) != Status::Ok) {
        return false;
    }
#if defined(NOVA_TRACE_UPDATES)
    if (app.update.enabled && Refresh(app) != Status::Ok) {
        return false;
    }
#endif
    if (input.suspended || app.state == t::State::Paused) {
        return true;
    }
#endif
    const uint64_t now = Now();
    if (!now || app.Play(now) != Status::Ok || !app.report.closed || !app.report.submitted ||
        app.receipt.frame != app.report.token || app.receipt.present != Status::Ok) {
        return false;
    }
#if defined(NOVA_GRAPHICS_TRACE)
    app.previousNs = now;
#else
    app.Finish();
#endif
    return true;
}

void BeginStop(App& app) noexcept {
    app.draining = true;
#if defined(NOVA_GRAPHICS_TRACE)
    if (t::Shutdown(app.channel) != Status::Ok) {
        app.failed = true;
    }
#endif
    if (app.config.display && g::Inspect(*app.config.display, app.stats) != Status::Ok) {
        app.failed = true;
    }
    nova::RuntimeInfo info{};
    if (nova::QueryRuntime(app.runtime, info) != Status::Ok) {
        app.failed = true;
    } else if (!info.stopRequested && info.state == nova::RuntimeState::Ready) {
        if (app.batch.serial && r::Untrack(*app.resources.store, app.batch).status != Status::Ok) {
            app.failed = true;
        }
        if (app.opened && !app.scenes.Close(*app.worlds.store)) {
            app.failed = true;
        }
    }
    // A stop requested in Game has already closed the services to new calls.
    // Service drain then owns all remaining batches and worlds.
    if (nova::RequestStop(app.runtime) != Status::Ok) {
        app.failed = true;
    }
}

bool Clean(const App& app, const nova::RuntimeInfo& info) noexcept {
    for (const auto& source : app.files) {
        if (source.refs.load() || source.retains.load() != source.releases.load()) {
            return false;
        }
    }
    return !app.resources.store && !app.worlds.store && !app.config.display && !app.ownsResources && !app.ownsWorlds &&
           info.firstError == Status::Ok && info.cleanupError == Status::Ok && app.stats.submitted &&
           app.stats.submitted == app.stats.presented;
}
} // namespace

bool App::Start(const g::Surface& surface, int argc, char** argv) noexcept {
    if (!argv || argc < 2 || !argv[1] || runtime.id || surface.width != kWidth || surface.height != kHeight) {
        return false;
    }
#if defined(NOVA_GRAPHICS_TRACE)
    constexpr uint32_t count = 2;
    constexpr uint32_t first = 3;
    constexpr auto profile = r::Profile::Development;
    if (argc != 15 || !ParseRun(argv[2], run)) {
        return false;
    }
    control = !strcmp(argv[1], "--trace");
#if defined(NOVA_GRAPHICS_TESTS)
    testLoss = !strcmp(argv[1], "--trace-loss");
    control = control || testLoss;
#endif
    bool readOnly = !strcmp(argv[1], "--trace-read");
#if defined(NOVA_TRACE_UPDATES)
    update.enabled = !strcmp(argv[1], "--update") || !strcmp(argv[1], "--update-read");
    control = control || !strcmp(argv[1], "--update");
    readOnly = readOnly || !strcmp(argv[1], "--update-read");
#endif
    if (!control && !readOnly) {
        return false;
    }
#else
    constexpr uint32_t count = 1;
    constexpr uint32_t first = 2;
    constexpr auto profile = r::Profile::Shipping;
    if (argc != 8 || strcmp(argv[1], "--play")) {
        return false;
    }
#endif
    for (uint32_t i = 0; i < count; ++i) {
        if (!sample::Parse(argv + first + 6 * i, files[i], inputs[i]) || inputs[i].profile != profile ||
            inputs[i].target != kTarget) {
            return false;
        }
    }
    resources.supports = sample::Supports;
    worlds.resources = r::WorldResources(resources);
#if defined(NOVA_TRACE_UPDATES)
    if (update.enabled) {
        scenes.ConfigureUpdate(worlds);
    } else
#endif
    {
        scenes.Configure(worlds);
    }
    config.surface = surface;
    const nova::RuntimeConfig options{this, Service};
    if (nova::CreateRuntime(nova::kRuntimeVersion, sizeof(options), &options, runtime) != Status::Ok) {
        return false;
    }
    ready = Initialize(*this);
    if (!ready) {
        Finish(true);
    }
    return true;
}

#if defined(NOVA_GRAPHICS_TRACE)
bool App::Accepting() const noexcept {
#if defined(NOVA_GRAPHICS_TESTS)
    if (lossStage) {
        return false;
    }
#endif
    return ready && games && channel && !quitting;
}

bool App::Exchange(const char* line, uint32_t size, char* out, uint32_t capacity, uint32_t& used) noexcept {
    used = 0;
#if defined(NOVA_TRACE_UPDATES)
    if (update.enabled) {
        return Accepting() && t::ExchangeProject(*channel, {this, CommandUpdate, ObserveUpdate}, line, size, out,
                                                 capacity, used) == Status::Ok;
    }
#endif
    return Accepting() && t::Exchange(*channel, line, size, out, capacity, used) == Status::Ok;
}
#endif

void App::Finish(bool error) noexcept {
    quitting = true;
    failed = failed || error;
#if defined(NOVA_GRAPHICS_TRACE)
    state = t::State::Stopping;
#endif
}

bool App::Tick() noexcept {
    ++ticks;
    if (!quitting && !Advance(*this)) {
        Finish(true);
    }
    if (!quitting) {
        return true;
    }
    if (!draining) {
        BeginStop(*this);
    }
    const Status status = nova::Pump(runtime);
    nova::RuntimeInfo info{};
    if (nova::QueryRuntime(runtime, info) != Status::Ok) {
        failed = true;
        return false;
    }
    failed = failed || !Progress(status);
    if (info.state != nova::RuntimeState::Stopped) {
        return true;
    }
    const bool clean = Clean(*this, info);
    const Status released = nova::Release(runtime);
    failed = failed || !clean || released != Status::Ok;
    fprintf(Log(), "statistics ticks=%u games=%llu submitted=%llu presented=%llu\n", ticks, U64(games),
            U64(stats.submitted), U64(stats.presented));
    if (failed) {
        fprintf(stderr, "application failed started=%u opened=%u ready=%u clean=%u release=%u\n", unsigned(started),
                unsigned(opened), unsigned(ready), unsigned(clean), unsigned(released));
    }
    return false;
}

int App::Exit() const noexcept {
    return ready && draining && !failed ? 0 : 1;
}
} // namespace sample_app
