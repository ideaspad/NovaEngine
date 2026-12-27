#include <nova/frame.hpp>
#include <nova/halo.hpp>

#include <stdio.h>

#if NOVA_SESSION_DEVELOPMENT
#include "session.hpp"

#include <string.h>
#endif

namespace {
using namespace nova;

#if NOVA_SESSION_DEVELOPMENT
using namespace nova::dev_session;

enum class Fixture {
    None, Unregistered, Starting, Dirty, Reused, Missing, Focus, Route, Disconnect, Recheck, Retry, Stop, Callback, Failure
};

struct FixtureName {
    const char* name;
    Fixture fixture;
};

constexpr FixtureName kFixtures[] = {
    {"unregistered", Fixture::Unregistered}, {"starting", Fixture::Starting}, {"dirty", Fixture::Dirty},
    {"reused", Fixture::Reused}, {"missing", Fixture::Missing}, {"focus", Fixture::Focus},
    {"route", Fixture::Route}, {"disconnect", Fixture::Disconnect}, {"recheck", Fixture::Recheck},
    {"retry", Fixture::Retry}, {"stop", Fixture::Stop}, {"callback", Fixture::Callback}, {"failure", Fixture::Failure}
};

struct Options {
    Fixture fixture = Fixture::None;
    bool allowWrite = false;
};

bool ParseOptions(int argc, char** argv, Options& out) noexcept {
    if (argc < 2 || strcmp(argv[1], "--local-session") != 0) {
        return false;
    }
    for (int i = 2; i < argc; ++i) {
        if (strcmp(argv[i], "--allow-write") == 0 && !out.allowWrite) {
            out.allowWrite = true;
        } else if (strcmp(argv[i], "--fixture") == 0 && out.fixture == Fixture::None && i + 1 < argc) {
            const char* name = argv[++i];
            for (const FixtureName& entry : kFixtures) {
                if (strcmp(name, entry.name) == 0) {
                    out.fixture = entry.fixture;
                    break;
                }
            }
            if (out.fixture == Fixture::None) {
                return false;
            }
        } else {
            return false;
        }
    }
    return true;
}

struct QueuedInput {
    uint64_t serial = 0;
    uint64_t request = 0;
    uint64_t seq = 0;
};

struct Controller {
    bool paused = false;
    bool deferredOnce = false;
    bool refusedOnce = false;
    uint32_t nextEvent = 0;
    uint64_t pendingStep = 0;
    uint64_t grant = 1;
    uint64_t pendingGrant = 0;
    uint64_t lastSeq = 0;
    uint64_t steps = 0;
    uint64_t simulation = 0;
    uint64_t completions = 0;
    uint64_t settlements = 0;
    uint64_t cleanups = 0;
    FrameToken open{};
    QueuedInput inputs[kInputCapacity]{};
    uint32_t count = 0;
};

Status Control(void* context, const ControlRequest& request, ControlReply& reply) noexcept;
#endif

struct Application {
    RuntimeToken runtime{};
    const halo::Api* api = nullptr;
    halo::Context* context = nullptr;
    halo::Token object{};
    FrameReport lastFrame{};
#if NOVA_SESSION_DEVELOPMENT
    Fixture fixture = Fixture::None;
    Controller controller{};

    Target Borrow() noexcept {
        return {runtime, api, context, object, api != nullptr, lastFrame, this, Control};
    }
#endif
};

Status Lifecycle(void* context, RuntimeToken runtime, Stage stage) noexcept {
    Application& app = *static_cast<Application*>(context);
    if (app.runtime != runtime) {
        return Status::Stale;
    }
    if (stage == Stage::Start) {
#if NOVA_SESSION_DEVELOPMENT
        if (app.fixture == Fixture::Unregistered) {
            return Status::Ok;
        }
#endif
        if (halo::Bind(halo::kContract, app.api).status != halo::Status::Ok || !app.api) {
            return Status::Incompatible;
        }
#if NOVA_SESSION_DEVELOPMENT
        if (app.fixture == Fixture::Starting) {
            return Status::Pending;
        }
#endif
    } else if (stage == Stage::Cleanup && app.context) {
#if NOVA_SESSION_DEVELOPMENT
        ++app.controller.cleanups;
#endif
        if (app.object.owner) {
            if (app.api->destroy(*app.context, app.object).status != halo::Status::Ok) {
                return Status::Failed;
            }
            app.object = {};
        }
        if (app.api->close(app.context).status != halo::Status::Ok) {
            return Status::Failed;
        }
    }
    return Status::Ok;
}

// Populate each application through its own game callback. Both the ordinary
// host and development queries use the very same object and provider table.
Status FirstFrame(void* context, const FrameView& frame) noexcept {
    Application& app = *static_cast<Application*>(context);
    if (app.runtime != frame.token.runtime || !app.api || app.context) {
        return Status::Conflict;
    }
    const halo::Api& api = *app.api;
    if (api.open(app.context).status != halo::Status::Ok || !app.context) {
        return Status::Failed;
    }
    halo::Definition definition{{17, 7}};
#if NOVA_SESSION_DEVELOPMENT
    if (app.fixture == Fixture::Missing) {
        definition.texture = {17};
    }
#endif
    if (api.create(*app.context, definition, app.object).status != halo::Status::Ok) {
        return Status::Failed;
    }
#if NOVA_SESSION_DEVELOPMENT
    if (app.fixture == Fixture::Reused) {
        const halo::Token retired = app.object;
        if (api.destroy(*app.context, retired).status != halo::Status::Ok) {
            return Status::Failed;
        }
        app.object = {};
        if (api.create(*app.context, definition, app.object).status != halo::Status::Ok ||
            app.object.owner != retired.owner || app.object.slot != retired.slot ||
            app.object.generation == retired.generation) {
            return Status::Failed;
        }
    }
    if (app.fixture == Fixture::Dirty &&
        api.setOpacity(*app.context, app.object, 0.75f).status != halo::Status::Ok) {
        return Status::Failed;
    }
#endif
    halo::Definition current{};
    if (api.read(*app.context, app.object, current).status != halo::Status::Ok ||
        current.texture.guid != definition.texture.guid || current.texture.hasLocalId != definition.texture.hasLocalId ||
        current.texture.localId != definition.texture.localId || current.opacity != definition.opacity) {
        return Status::Failed;
    }
    return Status::Ok;
}

bool Open(Application& app) noexcept {
    const RuntimeConfig config{&app, Lifecycle};
    if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, app.runtime) != Status::Ok) {
        return false;
    }
    const Status status = Start(app.runtime);
#if NOVA_SESSION_DEVELOPMENT
    if (app.fixture == Fixture::Starting) {
        return status == Status::Pending && app.api;
    }
    if (app.fixture == Fixture::Unregistered) {
        return status == Status::Ok && !app.api;
    }
#endif
    if (status != Status::Ok || RunHeadlessFrame(app.runtime, {0}, {&app, FirstFrame}, app.lastFrame) != Status::Ok) {
        return false;
    }
    return app.lastFrame.entered && app.lastFrame.closed && app.lastFrame.token.runtime == app.runtime;
}

#if NOVA_SESSION_DEVELOPMENT
void Reject(ControlReply& reply, const char* result, const char* reason) noexcept {
    reply.result = result;
    reply.reason = reason;
}

Status Enqueue(Application& app, InputEdge edge, uint64_t request, uint64_t seq, uint64_t& serial) noexcept {
    Controller& host = app.controller;
    const Status status = QueueInput(app.runtime, edge, serial);
    if (status == Status::Ok) {
        if (host.count == kInputCapacity || !serial) {
            return Status::Failed;
        }
        host.inputs[host.count++] = {serial, request, seq};
    }
    return status;
}

// Only the Runtime decides which edge reached which consumer. Every frame end
// or focus loss settles the complete pending prefix, including cancelled edges.
Status Collect(Application& app, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    for (uint32_t i = 0; i < host.count; ++i) {
        const QueuedInput& source = host.inputs[i];
        InputReceipt receipt{};
        if (TakeInputReceipt(app.runtime, receipt) != Status::Ok || receipt.serial != source.serial ||
            receipt.frame.runtime != app.runtime || reply.deliveryCount >= kInputCapacity) {
            return Status::Failed;
        }
        reply.deliveries[reply.deliveryCount++] = {source.request, source.seq, receipt};
    }
    host.count = 0;
    return Status::Ok;
}

Status Inject(Application& app, const ControlRequest& command, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    if (!command.seq || command.seq <= host.lastSeq) {
        Reject(reply, "stale", "sequence");
        return Status::Ok;
    }
    InputEdge edge = command.edge;
    edge.injected = true;
    const Status status = Enqueue(app, edge, command.request, command.seq, reply.serial);
    switch (status) {
        case Status::Ok: host.lastSeq = command.seq; break;
        case Status::Stale: Reject(reply, "stale", "focus"); break;
        case Status::Unavailable: Reject(reply, "rejected", reply.input.suspended ? "suspended" : "unfocused"); break;
        case Status::Capacity: Reject(reply, "rejected", "capacity"); break;
        default: return status;
    }
    return Status::Ok;
}

Status Deliver(void* context, RequestToken token, uint64_t) noexcept {
    Application& app = *static_cast<Application*>(context);
    if (app.runtime != token.runtime) {
        return Status::Stale;
    }
    ++app.controller.completions;
    return app.fixture == Fixture::Callback ? RequestStop(app.runtime) : Status::Ok;
}

void Settle(void* context, RequestToken, Status) noexcept {
    ++static_cast<Application*>(context)->controller.settlements;
}

Status Post(Application& app) noexcept {
    RequestToken token{};
    const Status started = BeginRequest(app.runtime, {&app, Deliver, Settle}, token);
    if (started != Status::Ok) {
        return started;
    }
    const Status posted = PostCompletion(token, 1);
    if (posted != Status::Ok && CancelRequest(token) != Status::Ok) {
        return Status::Failed;
    }
    return posted;
}

struct GameWork {
    Application& app;
    uint32_t advances = 0;
    bool stepping = false;
    uint32_t ui = 0;
    uint32_t game = 0;
};

bool ConsumeUi(void* context, const InputEdge& edge) noexcept {
    if (edge.code != 22) {
        return false;
    }
    ++static_cast<GameWork*>(context)->ui;
    return true;
}

void ConsumeGame(void* context, const InputEdge&) noexcept {
    ++static_cast<GameWork*>(context)->game;
}

Status GameFrame(void* context, const FrameView& view) noexcept {
    GameWork& work = *static_cast<GameWork*>(context);
    Application& app = work.app;
    if (view.token.runtime != app.runtime ||
        RouteInput(view.token, {&work, ConsumeUi, ConsumeGame}) != Status::Ok) {
        return Status::Failed;
    }
    for (uint32_t i = 0; i < work.advances; ++i) {
        halo::Definition current{};
        if (app.api->read(*app.context, app.object, current).status != halo::Status::Ok) {
            return Status::Failed;
        }
        ++app.controller.simulation;
    }
    if (work.stepping && app.fixture == Fixture::Stop) {
        return RequestStop(app.runtime);
    }
    return work.stepping && app.fixture == Fixture::Failure ? Status::Failed : Status::Ok;
}

// The focus fixture is already between dispatch and end when the pipe opens.
// The work and its context must outlive that boundary, even on immediate EOF.
Status OpenBoundary(Application& app, GameWork& work) noexcept {
    FrameToken& token = app.controller.open;
    if (BeginFrame(app.runtime, {1}, token) != Status::Ok) {
        return Status::Failed;
    }
    return DispatchFrame(app.runtime, token, {&work, GameFrame});
}

Status FinishBoundary(Application& app, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    if (!host.open.frameId) {
        return Status::Ok;
    }
    reply.event = "finish_open";
    reply.frameAttempted = true;
    const Status ended = EndFrame(app.runtime, host.open, reply.frame);
    if (!reply.frame.closed) {
        return Status::Failed;
    }
    host.open = {};
    app.lastFrame = reply.frame;
    return ended == Status::Ok ? Collect(app, reply) : ended;
}

Status FinishGame(Application& app, const GameWork& work, ControlReply& reply) noexcept {
    app.lastFrame = reply.frame;
    if (Collect(app, reply) != Status::Ok) {
        return Status::Failed;
    }
    uint32_t ui = 0;
    uint32_t game = 0;
    for (uint64_t i = 0; i < reply.deliveryCount; ++i) {
        const InputResult result = reply.deliveries[i].receipt.result;
        ui += result == InputResult::Ui ? 1u : 0u;
        game += result == InputResult::Game ? 1u : 0u;
    }
    if (ui != work.ui || game != work.game) {
        return Status::Failed;
    }
    RuntimeInfo info{};
    if (QueryRuntime(app.runtime, info) != Status::Ok) {
        return Status::Failed;
    }
    if (info.stopRequested) {
        app.controller.paused = false;
        if (Pump(app.runtime) != Status::Ok || QueryRuntime(app.runtime, info) != Status::Ok ||
            info.state != RuntimeState::Stopped) {
            return Status::Failed;
        }
    }
    if (reply.frame.firstError != Status::Ok && reply.frame.firstError != Status::Cancelled) {
        Reject(reply, "failed", "frame");
    }
    return Status::Ok;
}

Status RunFrame(Application& app, bool stepping, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    GameWork work{app, 1, stepping};
    bool available = true;
    if (stepping) {
        if (app.fixture == Fixture::Focus) {
            work.advances = 0;
        } else if (app.fixture == Fixture::Route) {
            work.advances = host.steps == 0 ? 3u : 0u;
            if (!host.steps && reply.input.focused && host.count < kInputCapacity) {
                uint64_t serial = 0;
                const InputEdge edge{reply.input.generation, InputKind::Press, 23, false};
                if (Enqueue(app, edge, 0, 23, serial) != Status::Ok) {
                    return Status::Failed;
                }
                reply.event = "host_input";
            }
        } else if (app.fixture == Fixture::Retry && !host.refusedOnce) {
            host.refusedOnce = true;
            available = false;
            reply.event = "begin_refused";
        } else if (app.fixture == Fixture::Callback) {
            reply.event = "callback";
            if (Post(app) != Status::Ok) {
                return Status::Failed;
            }
        } else if (app.fixture == Fixture::Failure) {
            reply.event = "failure";
        } else if (app.fixture == Fixture::Stop) {
            reply.event = "stop";
        }
    }
    reply.frameAttempted = true;
    const FrameOpportunity opportunity{app.lastFrame.token.frameId + 1, available};
    const Status status = RunHeadlessFrame(app.runtime, opportunity, {&work, GameFrame}, reply.frame);
    if (!reply.frame.closed) {
        Reject(reply, "rejected", "begin");
        reply.error = status == Status::Unavailable ? "unavailable" : "failed";
        return Status::Ok;
    }
    if (stepping) {
        ++host.steps;
    }
    return FinishGame(app, work, reply);
}

Status CancelPending(Application& app, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    reply.cancelledRequest = host.pendingStep;
    host.pendingStep = 0;
    // The headless controller has a dedicated input source. Retire its
    // generation before another controller can inherit held keys or captures.
    if (reply.input.focused && (host.count || reply.input.pressed || reply.input.captured)) {
        if (SetFocus(app.runtime, false) != Status::Ok || Collect(app, reply) != Status::Ok ||
            SetFocus(app.runtime, true) != Status::Ok) {
            return Status::Failed;
        }
    }
    return Status::Ok;
}

Status FocusEvent(Application& app, ControlReply& reply) noexcept {
    switch (app.controller.nextEvent++) {
        case 0:
            reply.event = "technical";
            return Post(app);
        case 1: {
            reply.event = "focus_lost";
            if (SetFocus(app.runtime, false) != Status::Ok || Collect(app, reply) != Status::Ok) {
                return Status::Failed;
            }
            InputState input{};
            if (QueryInput(app.runtime, input) != Status::Ok) {
                return Status::Failed;
            }
            // A host-produced edge must be refused even with the new generation.
            uint64_t serial = 0;
            const InputEdge edge{input.generation, InputKind::Press, 20, false};
            const Status status = QueueInput(app.runtime, edge, serial);
            return status == Status::Unavailable && !serial ? Status::Ok : Status::Failed;
        }
        case 2:
            reply.event = "focus_gained";
            return SetFocus(app.runtime, true);
        default:
            return Status::Ok;
    }
}

Status RouteEvent(Application& app, ControlReply& reply) noexcept {
    switch (app.controller.nextEvent++) {
        case 0:
            reply.event = "suspend";
            if (SetSuspended(app.runtime, true) != Status::Ok) {
                return Status::Failed;
            }
            return Collect(app, reply);
        case 1:
            reply.event = "unsuspend";
            return SetSuspended(app.runtime, false);
        case 2:
            reply.event = "focus_gained";
            return SetFocus(app.runtime, true);
        default:
            return Status::Ok;
    }
}

Status AdvanceHost(Application& app, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    if (host.open.frameId) {
        return FinishBoundary(app, reply);
    }
    if (Pump(app.runtime) != Status::Ok) {
        return Status::Failed;
    }
    if (!host.paused) {
        return RunFrame(app, false, reply);
    }
    if (app.fixture == Fixture::Focus) {
        return FocusEvent(app, reply);
    }
    if (app.fixture == Fixture::Route) {
        return RouteEvent(app, reply);
    }
    if (app.fixture == Fixture::Recheck && host.pendingStep) {
        // Simulate the host revoking a local grant while one step is queued.
        // A new grant does not validate work accepted under the previous one.
        ++host.grant;
        if (host.pendingGrant != host.grant) {
            reply.event = "revoked";
            Reject(reply, "denied", "revoked");
            return CancelPending(app, reply);
        }
    }
    return Status::Ok;
}

Status Apply(Application& app, const ControlRequest& command, ControlReply& reply) noexcept {
    Controller& host = app.controller;
    if (command.op == ControlOp::Detach) {
        if (FinishBoundary(app, reply) != Status::Ok) {
            return Status::Failed;
        }
        reply.event = "detach";
        host.lastSeq = 0;
        ++host.grant;
        return CancelPending(app, reply);
    }
    if (command.op == ControlOp::Pump) {
        return AdvanceHost(app, reply);
    }
    if (command.op == ControlOp::Pause) {
        const Status closed = FinishBoundary(app, reply);
        if (closed == Status::Ok) {
            host.paused = true;
        }
        return closed;
    }
    if (host.open.frameId) {
        Reject(reply, "conflict", "in_frame");
    } else if (host.pendingStep) {
        Reject(reply, "rejected", "pending");
    } else if (reply.input.suspended) {
        Reject(reply, "rejected", "suspended");
    } else if (command.op == ControlOp::Inject) {
        return Inject(app, command, reply);
    } else if (command.op == ControlOp::Resume) {
        host.paused = false;
    } else if (command.op == ControlOp::Step) {
        if (!host.paused) {
            Reject(reply, "rejected", "not_paused");
        } else if (!host.deferredOnce && (app.fixture == Fixture::Disconnect || app.fixture == Fixture::Recheck)) {
            host.deferredOnce = true;
            host.pendingStep = command.request;
            host.pendingGrant = host.grant;
            reply.event = "deferred";
        } else {
            return RunFrame(app, true, reply);
        }
    } else {
        return Status::Invalid;
    }
    return Status::Ok;
}

Status Control(void* context, const ControlRequest& command, ControlReply& reply) noexcept {
    Application& app = *static_cast<Application*>(context);
    const Controller& host = app.controller;
    RuntimeInfo info{};
    reply = {};
    if (QueryRuntime(app.runtime, info) != Status::Ok || QueryInput(app.runtime, reply.input) != Status::Ok) {
        return Status::Failed;
    }
    if (command.op != ControlOp::Query && !info.stopRequested && app.context) {
        const Status status = Apply(app, command, reply);
        if (status != Status::Ok || QueryRuntime(app.runtime, info) != Status::Ok ||
            QueryInput(app.runtime, reply.input) != Status::Ok) {
            return Status::Failed;
        }
    } else if (command.op != ControlOp::Query && command.op != ControlOp::Detach) {
        if (info.stopRequested) {
            Reject(reply, "stale", "stopped");
        } else {
            Reject(reply, app.api ? "unavailable" : "unsupported", app.api ? "not_ready" : "not_registered");
        }
    }
    if (!reply.frameAttempted) {
        reply.frame = app.lastFrame;
    }
    if (reply.frame.firstError != Status::Ok) {
        reply.error = reply.frame.firstError == Status::Cancelled ? "cancelled" : "failed";
    }
    reply.dev = info.stopRequested ? "stopped" : host.paused ? "paused" : "running";
    reply.pending = host.count;
    reply.pendingRequest = host.pendingStep;
    reply.simulation = host.simulation;
    reply.cleanups = host.cleanups;
    reply.completions = host.completions;
    reply.settlements = host.settlements;
    return Status::Ok;
}

int Serve(Application& a, Application& b, bool allowWrite) noexcept {
    if ((a.context && SetFocus(a.runtime, true) != Status::Ok) || SetFocus(b.runtime, true) != Status::Ok) {
        return 1;
    }
    GameWork work{a};
    const bool ready = a.fixture != Fixture::Focus || OpenBoundary(a, work) == Status::Ok;
    Target first = a.Borrow();
    Target second = b.Borrow();
    const int result = ready ? RunLocal(first, second, allowWrite) : 1;
    ControlReply terminal{};
    return FinishBoundary(a, terminal) == Status::Ok ? result : 1;
}
#endif

bool Close(Application& app) noexcept {
    if (!app.runtime.id) {
        return true;
    }
    if (RequestStop(app.runtime) != Status::Ok) {
        return false;
    }
    // This host owns no asynchronous drains. Cleanup errors still require a release.
    const Status stopped = Pump(app.runtime);
    const Status released = Release(app.runtime);
    return stopped == Status::Ok && released == Status::Ok && !app.context && !app.object.owner;
}

} // namespace

int main(int argc, char** argv) {
    Application a{};
    Application b{};
#if NOVA_SESSION_DEVELOPMENT
    Options options{};
    if (argc != 1 && !ParseOptions(argc, argv, options)) {
        return 2;
    }
    a.fixture = options.fixture;
#else
    (void)argv;
    if (argc != 1) {
        return 2;
    }
#endif

    int result = 1;
    if (Open(a) && Open(b)) {
#if NOVA_SESSION_DEVELOPMENT
        if (argc != 1) {
            result = Serve(a, b, options.allowWrite);
        } else
#endif
        {
            const int written = printf("Headless A=%u:%u frame=%llu B=%u:%u frame=%llu\n",
                                       a.runtime.id, a.runtime.generation,
                                       static_cast<unsigned long long>(a.lastFrame.token.frameId),
                                       b.runtime.id, b.runtime.generation,
                                       static_cast<unsigned long long>(b.lastFrame.token.frameId));
            result = written < 0 ? 1 : 0;
        }
    }
    const bool closedB = Close(b);
    const bool closedA = Close(a);
    return closedA && closedB ? result : 1;
}

