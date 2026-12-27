#include "events.hpp"

#include <nova/runtime.hpp>

#include <stdio.h>

namespace {
using namespace nova;
using namespace nova::sample;

struct Ticket {
    RuntimeToken runtime{};
    uint32_t serial = 0;
    constexpr bool operator==(const Ticket&) const noexcept = default;
};

// Caller-owned sample, not a Runtime scheduler. Completion messages carry
// values only. The sole payload lives with the request until settlement.
struct Request {
    Ticket ticket{};
    bool ownsPayload = false;
    unsigned settlements = 0;
    unsigned releases = 0;
    unsigned callbacks = 0;

    void Settle() noexcept {
        ++settlements;
        if (ownsPayload) {
            ownsPayload = false;
            ++releases;
        }
    }

    Status Deliver(Ticket message) noexcept {
        RuntimeInfo info{};
        const Status status = QueryRuntime(message.runtime, info);
        if (status != Status::Ok) {
            return status;
        }
        if (message != ticket || !ownsPayload) {
            return Status::Stale;
        }
        if (info.state != RuntimeState::Ready || info.stopRequested) {
            return Status::Cancelled;
        }
        Settle();
        ++callbacks;
        return Status::Ok;
    }
};

enum class Scenario { FailB, StopInApp, Recover };

struct Host {
    Scenario scenario;
    EventLog log{};
    Request request{};
    bool moduleA = false;
    bool moduleB = false;
    bool appEntered = false;

    Status Handle(RuntimeToken token, Stage stage) noexcept {
        switch (stage) {
            case Stage::Start:
                moduleA = true;
                return log.Push(Event::PrepareA) ? Status::Pending : Status::Capacity;
            case Stage::Poll:
                moduleB = true;
                if (!log.Push(Event::PrepareB)) {
                    return Status::Capacity;
                }
                if (scenario == Scenario::FailB) {
                    return Status::Failed;
                }
                appEntered = true;
                if (!log.Push(Event::EnterApp)) {
                    return Status::Capacity;
                }
                request = {{token, 1}, true};
                if (scenario == Scenario::StopInApp) {
                    RuntimeInfo info{};
                    if (RequestStop(token) != Status::Ok || QueryRuntime(token, info) != Status::Ok ||
                        !info.stopRequested || info.state != RuntimeState::Starting) {
                        return Status::Failed;
                    }
                }
                return Status::Ok;
            case Stage::Cancel:
                if (request.ownsPayload) {
                    request.Settle();
                }
                return log.Push(Event::Cancel) ? Status::Ok : Status::Capacity;
            case Stage::Drain:
                if (appEntered && request.Deliver(request.ticket) != Status::Stale) {
                    return Status::Failed;
                }
                return log.Push(Event::Drain) ? Status::Ok : Status::Capacity;
            case Stage::Cleanup:
                if ((appEntered && !log.Push(Event::CleanupApp)) || (moduleB && !log.Push(Event::ReleaseB)) ||
                    (moduleA && !log.Push(Event::ReleaseA))) {
                    return Status::Capacity;
                }
                appEntered = false;
                moduleB = false;
                moduleA = false;
                return Status::Ok;
        }
        return Status::Invalid;
    }
};

Status Lifecycle(void* context, RuntimeToken token, Stage stage) noexcept {
    return static_cast<Host*>(context)->Handle(token, stage);
}

bool Open(Host& host, RuntimeToken& token) {
    const RuntimeConfig config{&host, Lifecycle};
    const Status expected = host.scenario == Scenario::FailB ? Status::Failed : Status::Ok;
    const RuntimeState state = host.scenario == Scenario::Recover ? RuntimeState::Ready : RuntimeState::Stopping;
    RuntimeInfo info{};
    return CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) == Status::Ok &&
           Start(token) == Status::Pending && Pump(token) == expected && QueryRuntime(token, info) == Status::Ok &&
           info.state == state && info.firstError == expected &&
           (expected == Status::Ok || info.failedStage == Stage::Poll);
}

bool Close(Host& host, RuntimeToken token) {
    RuntimeInfo info{};
    return RequestStop(token) == Status::Ok && RequestStop(token) == Status::Ok && Pump(token) == Status::Ok &&
           Pump(token) == Status::Ok && QueryRuntime(token, info) == Status::Ok && info.state == RuntimeState::Stopped &&
           info.cleanupError == Status::Ok && !host.appEntered && !host.moduleA && !host.moduleB &&
           Release(token) == Status::Ok && QueryRuntime(token, info) == Status::Stale;
}

bool Replay() {
    Host failed{Scenario::FailB};
    RuntimeToken token{};
    if (!Open(failed, token) || !Close(failed, token) || !failed.log.Matches(kFailB)) {
        return false;
    }
    printf("B failed after acquisition: A B cancel drain -B -A; app cleanup=0\n");

    Host stopped{Scenario::StopInApp};
    RuntimeToken old{};
    if (!Open(stopped, old) || !Close(stopped, old) || !stopped.log.Matches(kStopInApp)) {
        return false;
    }
    printf("Stop during init: A B app cancel drain -app -B -A; app cleanup=1\n");

    Host recovered{Scenario::Recover};
    RuntimeToken next{};
    if (!Open(recovered, next) || old.id != next.id || old.generation == next.generation) {
        return false;
    }
    Request& active = recovered.request;
    const Request& cancelled = stopped.request;
    for (unsigned i = 0; i < 2; ++i) {
        if (active.Deliver(cancelled.ticket) != Status::Stale) {
            return false;
        }
    }
    if (cancelled.settlements != 1 || cancelled.releases != 1 || cancelled.callbacks != 0 ||
        active.Deliver({next, 2}) != Status::Stale || active.settlements || active.callbacks || active.releases ||
        active.Deliver(active.ticket) != Status::Ok || active.Deliver(active.ticket) != Status::Stale ||
        !Close(recovered, next) || !recovered.log.Matches(kStopInApp) ||
        active.settlements != 1 || active.releases != 1 || active.callbacks != 1) {
        return false;
    }
    printf("Old %u/%u late x2: settlements=%u releases=%u callbacks=%u; new %u/%u callbacks=%u\n",
           old.id, old.generation, cancelled.settlements, cancelled.releases, cancelled.callbacks,
           next.id, next.generation, active.callbacks);
    return true;
}
} // namespace

int main() {
    return Replay() ? 0 : 1;
}
