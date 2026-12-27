#include "trace_internal.hpp"

#include <new>

namespace nova::trace {
Status Start(const Host& host, Channel*& out) noexcept {
    if (out || !host.run || !host.runtime.id || !host.runtime.generation || !host.inspect || !host.execute) {
        return Status::Invalid;
    }
    RuntimeInfo info{};
    const Status live = QueryRuntime(host.runtime, info);
    if (live != Status::Ok) {
        return live;
    }
    if (info.state != RuntimeState::Ready) {
        return Status::Unavailable;
    }
    auto* channel = new (std::nothrow) Channel{};
    if (!channel) {
        return Status::Capacity;
    }
    channel->host = host;
    out = channel;
    return Status::Ok;
}

namespace {
Status DispatchLine(Channel& channel, const Project* project, const char* line, uint32_t size, char* out,
                    uint32_t capacity, uint32_t& used) noexcept {
    used = 0;
    RuntimeInfo info{};
    const Status owner = QueryRuntime(channel.host.runtime, info);
    if (owner != Status::Ok) {
        return owner;
    }
    if (channel.busy || info.state == RuntimeState::InFrame) {
        return Status::Reentrant;
    }
    if (!out || (!line && size)) {
        return Status::Invalid;
    }
    // Refuse a short buffer before a mutating request can reach the application.
    if (capacity <= kReplyBytes) {
        return Status::Capacity;
    }
    channel.busy = true;
    detail::ProjectCall call{project};
    Reply reply{};
    Request request{};
    if (line && size && size <= kCommandBytes &&
        detail::Parse(line, size, request, project ? &call : nullptr) == Status::Ok) {
        detail::Process(channel, request, reply, project ? &call : nullptr);
    } else {
        reply.run = channel.host.run;
        reply.result = "invalid";
        reply.reason = "syntax";
    }
    Properties observation{};
    const bool attached = project && reply.session;
    const bool unavailable = attached && project->observe(project->context, reply, observation) != Status::Ok;
    Status status =
        unavailable ? Status::Invalid : detail::Format(reply, out, capacity, used, attached ? &observation : nullptr);
    if (status == Status::Capacity || (attached && status == Status::Invalid)) {
        // Preserve correlation and the consumed sequence even if the project
        // cannot supply evidence. An already executed action cannot be undone.
        reply.view = {};
        reply.page = {};
        reply.image = false;
        reply.result = "unavailable";
        reply.reason = status == Status::Capacity ? "response_capacity" : "project_evidence";
        status = detail::Format(reply, out, capacity, used);
    }
    channel.busy = false;
    return status;
}
} // namespace

Status Exchange(Channel& channel, const char* line, uint32_t size, char* out, uint32_t capacity,
                uint32_t& used) noexcept {
    return DispatchLine(channel, nullptr, line, size, out, capacity, used);
}

Status ExchangeProject(Channel& channel, const Project& project, const char* line, uint32_t size, char* out,
                       uint32_t capacity, uint32_t& used) noexcept {
    if (!project.command || !project.observe) {
        used = 0;
        return Status::Invalid;
    }
    return DispatchLine(channel, &project, line, size, out, capacity, used);
}

void DeviceLost(Channel& channel, uint64_t device) noexcept {
    RuntimeInfo info{};
    if (QueryRuntime(channel.host.runtime, info) == Status::Ok && !channel.busy && channel.history && device) {
        Lost(*channel.history, device);
    }
}

Status Shutdown(Channel*& channel) noexcept {
    if (!channel) {
        return Status::Ok;
    }
    RuntimeInfo info{};
    const Status owner = QueryRuntime(channel->host.runtime, info);
    if (owner == Status::WrongThread) {
        return owner;
    }
    if (channel->busy || info.state == RuntimeState::InFrame) {
        return Status::Reentrant;
    }
    channel->busy = true;
    const Status status = detail::Disconnect(*channel);
    Close(channel->history);
    delete channel;
    channel = nullptr;
    return status;
}
} // namespace nova::trace
