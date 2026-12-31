#include "trace_internal.hpp"

namespace nova::trace::detail {
namespace {

// All channels for a live Runtime execute on its owner thread. Keep session
// numbers unique across channel restarts, without retaining any host pointers.
struct Sessions {
    uint32_t generation = 0;
    uint64_t issued = 0;
    uint64_t controller = 0;
};
thread_local Sessions sessions[kRuntimeCapacity]{};

void Reject(Reply& reply, const char* result, const char* reason) noexcept {
    reply.result = result;
    reply.reason = reason;
}

void Report(Reply& reply, Status status, const char* reason) noexcept {
    switch (status) {
        case Status::Ok:
            return;
        case Status::Pending:
            return Reject(reply, "pending", reason);
        case Status::Stale:
            return Reject(reply, "expired", reason);
        case Status::Invalid:
            return Reject(reply, "invalid", reason);
        case Status::Conflict:
            return Reject(reply, "conflict", reason);
        case Status::Incompatible:
            return Reject(reply, "incompatible", reason);
        case Status::Unsupported:
        case Status::Unavailable:
        case Status::Capacity:
            return Reject(reply, "unavailable", reason);
        default:
            return Reject(reply, "failed", reason);
    }
}

bool Terminal(State state) noexcept {
    return state == State::Stopping || state == State::Stopped;
}

// Never associate a replacement runtime's snapshot with this channel.
Status Inspect(const Host& host, Snapshot& out) noexcept {
    Snapshot current{};
    const Status result = host.inspect(host.context, current);
    if (result != Status::Ok) {
        return result;
    }
    const resources::Version& version = current.current.version;
    if (version.runtime != host.runtime && (!Terminal(current.state) || version.runtime.id)) {
        return Status::Stale;
    }
    out = current;
    return Status::Ok;
}

void Bind(const Channel& channel, const Client& client, Reply& reply) noexcept {
    reply.session = client.session;
    reply.control = client.control;
    reply.runtime = channel.host.runtime;
}

void Hello(Channel& channel, const Request& request, Reply& reply) noexcept {
    const Host& host = channel.host;
    if (request.protocol != kProtocol) {
        return Reject(reply, "incompatible", "protocol");
    }
    if (request.control && !host.allowControl) {
        return Reject(reply, "denied", "control_disabled");
    }
    Sessions& shared = sessions[host.runtime.id - 1];
    if (request.control && shared.generation == host.runtime.generation && shared.controller) {
        return Reject(reply, "conflict", "controller");
    }
    Client* slot = nullptr;
    for (Client& client : channel.clients) {
        if (!client.session && !slot) {
            slot = &client;
        }
    }
    if (!slot) {
        return Reject(reply, "unavailable", "sessions");
    }
    Snapshot snapshot{};
    const Status inspected = Inspect(host, snapshot);
    if (inspected != Status::Ok) {
        return Report(reply, inspected, "inspect");
    }
    if (Terminal(snapshot.state)) {
        return Reject(reply, "unavailable", "stopped");
    }
    // Inspection may have opened a sibling channel or replaced the runtime.
    RuntimeInfo info{};
    const Status live = QueryRuntime(host.runtime, info);
    if (live != Status::Ok || info.state != RuntimeState::Ready) {
        return Report(reply, live == Status::Ok ? Status::Unavailable : live, "runtime");
    }
    if (shared.generation != host.runtime.generation) {
        shared = {host.runtime.generation};
    }
    if (shared.issued == UINT64_MAX) {
        return Reject(reply, "unavailable", "sessions");
    }
    if (request.control) {
        if (shared.controller) {
            return Reject(reply, "conflict", "controller");
        }
        const Status opened = Open(host.runtime, host.limits, channel.history);
        if (opened != Status::Ok) {
            return Report(reply, opened, "history");
        }
    }
    *slot = {++shared.issued, 0, request.control};
    if (request.control) {
        shared.controller = slot->session;
    }
    Bind(channel, *slot, reply);
    reply.snapshot = snapshot;
}

void ReadHistory(const Channel& channel, const Request& request, Reply& reply) noexcept {
    if (!channel.history) {
        return Reject(reply, "unavailable", "history");
    }
    // A historical key describes the original submission, even after a remount.
    const Status found = Find(*channel.history, request.key, reply.view);
    if (found != Status::Ok) {
        return Report(reply, found, "history");
    }
    reply.frames[0] = reply.view.frame;
    reply.frameCount = 1;
    if (request.op == Op::Region) {
        return Report(reply, Query(reply.view, request.region, reply.page), "region");
    }
    switch (reply.view.frame.readback) {
        case Readback::Ready:
            reply.image = true;
            return;
        case Readback::Pending:
            return Reject(reply, "pending", "readback");
        case Readback::NotRequested:
            return Reject(reply, "unavailable", "not_requested");
        case Readback::Lost:
            return Reject(reply, "unavailable", "lost");
        case Readback::Timeout:
            return Reject(reply, "unavailable", "timeout");
        case Readback::Failed:
            return Reject(reply, "failed", "readback");
    }
}

// Revoke even if the application is stopping or a cleanup callback fails.
Status Detach(Channel& channel, Client& client, const Request& request, Reply& reply) noexcept {
    const bool control = client.control;
    client = {};
    if (!control) {
        return Status::Ok;
    }
    const Host& host = channel.host;
    const Status cancelled = CancelInputs(host.runtime, channel.inputs, reply);
    const Status detached = host.execute(host.context, request, channel.history, reply);
    Close(channel.history);
    Sessions& shared = sessions[host.runtime.id - 1];
    if (shared.generation == host.runtime.generation && shared.controller == request.session) {
        shared.controller = 0;
    }
    return cancelled == Status::Ok ? detached : cancelled;
}

void Execute(Channel& channel, const Request& request, Reply& reply, const ProjectCall* call) noexcept {
    const Host& host = channel.host;
    if (request.op == Op::Inject) {
        return Report(reply, Inject(host.runtime, channel.inputs, request, reply), "input");
    }
    if (request.op == Op::Stop) {
        // Only shutdown or an explicit focus event should revoke host input.
        const Status lost = SetFocus(host.runtime, false);
        if (lost != Status::Ok) {
            return Report(reply, lost, "focus");
        }
        const Status status = Collect(host.runtime, channel.inputs, reply);
        if (status != Status::Ok) {
            return Report(reply, status, "cancel");
        }
    }
    Status status;
    if (request.op == Op::Project) {
        // A project command is scoped to this exchange. Never dispatch it as a host operation.
        if (!call || !call->project || !call->project->command || !call->text || !call->size ||
            call->size > kCommandBytes) {
            return Reject(reply, "unavailable", "project");
        }
        status = call->project->command(call->project->context, request, call->text, call->size);
    } else {
        status = host.execute(host.context, request, channel.history, reply);
    }
    // A failed application frame can still consume queued input.
    const Status collected = Collect(host.runtime, channel.inputs, reply);
    if (collected != Status::Ok) {
        return Report(reply, collected, "collect");
    }
    Report(reply, status, request.op == Op::Project ? "project" : "execute");
}

void Dispatch(Channel& channel, Client& client, const Request& request, Reply& reply,
              const ProjectCall* call) noexcept {
    Bind(channel, client, reply);
    // Once bound, even a version or permission failure consumes the request number.
    const bool expired = request.seq <= client.last;
    if (!expired) {
        client.last = request.seq;
    }
    const Host& host = channel.host;
    const Status inspected = Inspect(host, reply.snapshot);
    if (expired) {
        return Reject(reply, "expired", "sequence");
    }
    if (inspected != Status::Ok) {
        return Report(reply, inspected, "inspect");
    }
    if (request.key.frame.runtime != host.runtime) {
        return Reject(reply, "expired", "runtime");
    }
    const Op op = request.op;
    if (op != Op::Detach && Terminal(reply.snapshot.state)) {
        return Reject(reply, "unavailable", "stopped");
    }
    if (op == Op::Region || op == Op::Image) {
        return ReadHistory(channel, request, reply);
    }
    const resources::MountInfo& current = reply.snapshot.current;
    if (request.key.buildId != current.buildId) {
        return Reject(reply, "incompatible", "build");
    }
    if (request.key.revision != current.version.revision || request.key.mount != current.version.mount) {
        return Reject(reply, "expired", "catalog");
    }
    if (op == Op::Query) {
        return;
    }
    if (op == Op::Detach) {
        const Status detached = Detach(channel, client, request, reply);
        Report(reply, detached, "detach");
    } else {
        if (!client.control || !host.allowControl) {
            return Reject(reply, "denied", "read_only");
        }
        const bool needsPause = op == Op::Step || op == Op::Project;
        if (reply.snapshot.input.suspended && (op == Op::Resume || needsPause || op == Op::Inject)) {
            return Reject(reply, "unavailable", "suspended");
        }
        if (needsPause && reply.snapshot.state != State::Paused) {
            return Reject(reply, "conflict", "not_paused");
        }
        Execute(channel, request, reply, call);
    }
    // Begin can publish a new mount. Report the actual post-action state.
    const Status refreshed = Inspect(host, reply.snapshot);
    if (refreshed != Status::Ok) {
        reply.snapshot = {};
        Report(reply, refreshed, "inspect");
    }
}

} // namespace

void Process(Channel& channel, const Request& request, Reply& reply, const ProjectCall* call) noexcept {
    reply = {};
    reply.run = channel.host.run;
    reply.seq = request.seq;
    // Session numbers can recur in a new process. Reject its predecessor before looking up the slot.
    if (request.run != channel.host.run) {
        return Reject(reply, "expired", "run");
    }
    if (request.op == Op::Hello) {
        return Hello(channel, request, reply);
    }
    for (Client& client : channel.clients) {
        if (client.session && client.session == request.session) {
            return Dispatch(channel, client, request, reply, call);
        }
    }
    Reject(reply, "expired", "session");
}

Status Disconnect(Channel& channel) noexcept {
    Status result = Status::Ok;
    for (Client& client : channel.clients) {
        if (client.control) {
            Request request{};
            request.op = Op::Detach;
            request.run = channel.host.run;
            request.session = client.session;
            request.key.frame.runtime = channel.host.runtime;
            Reply reply{};
            reply.run = request.run;
            Bind(channel, client, reply);
            result = Detach(channel, client, request, reply);
        } else {
            client = {};
        }
    }
    return result;
}

} // namespace nova::trace::detail
