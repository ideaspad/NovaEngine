#include <nova/frame.hpp>

#include <stdio.h>
#include <stdlib.h>

namespace {
using namespace nova;

void Require(bool valid, int line, const char* expression) noexcept {
    if (!valid) {
        fprintf(stderr, "hooks.cpp:%d failed %s\n", line, expression);
        exit(1);
    }
}
#define NOVA_REQUIRE(expression) Require((expression), __LINE__, #expression)

void CheckState(RuntimeToken runtime, RuntimeState expected, bool stop = false) {
    RuntimeInfo info{};
    NOVA_REQUIRE(QueryRuntime(runtime, info) == Status::Ok && info.token == runtime);
    NOVA_REQUIRE(info.state == expected && info.stopRequested == stop);
}

RuntimeToken Create(RuntimeConfig config = {}) {
    RuntimeToken token{};
    NOVA_REQUIRE(CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) == Status::Ok);
    return token;
}

Status Bind(RuntimeToken runtime, const FrameMaintenance& table) {
    return BindMaintenance(runtime, kMaintenanceVersion, sizeof(table), &table);
}

enum class StopAt { Never, Prepare, Publish };

struct Host {
    RuntimeToken runtime{};
    RuntimeToken peer{};
    Status preparation = Status::Ok;
    StopAt stop = StopAt::Never;
    unsigned pumps = 0;
    unsigned attempts = 0;
    FrameToken proposed{};
    FrameToken published{};
    FrameView played{};
    unsigned games = 0;
    unsigned keys = 0;
    RequestToken requests[4]{};
    RequestToken postOnPrepare{};
    RequestToken postOnPublish{};
    unsigned delivered = 0;
    unsigned settled = 0;
    bool nested = false;

    static Status Prepare(void* context, FrameToken frame) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_REQUIRE(frame.runtime == host.runtime);
        CheckState(host.runtime, RuntimeState::Ready);
        host.CheckBoundaries();
        host.proposed = frame;
        if (frame.frameId) {
            ++host.attempts;
            NOVA_REQUIRE(frame.frameId == host.published.frameId + 1);
        } else {
            ++host.pumps;
        }
        Post(host.postOnPrepare);
        if (host.stop == StopAt::Prepare) {
            NOVA_REQUIRE(RequestStop(host.runtime) == Status::Ok);
            CheckState(host.runtime, RuntimeState::Ready, true);
        }
        return host.preparation;
    }

    static void Publish(void* context, FrameToken frame) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_REQUIRE(frame == host.proposed && frame.frameId == host.published.frameId + 1);
        CheckState(host.runtime, RuntimeState::InFrame);
        RuntimeFailures failures{};
        NOVA_REQUIRE(QueryFailures(frame.runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        NOVA_REQUIRE(failures.lastFrame.point == FailurePoint::None);
        host.CheckBoundaries();
        host.published = frame;
        Post(host.postOnPublish);
        if (host.stop == StopAt::Publish) {
            NOVA_REQUIRE(RequestStop(host.runtime) == Status::Ok);
            CheckState(host.runtime, RuntimeState::InFrame, true);
        }
    }

    void CheckBoundaries() {
        NOVA_REQUIRE(!nested);
        nested = true;
        const RuntimeToken targets[]{runtime, peer};
        for (RuntimeToken target : targets) {
            if (!target.id) {
                continue;
            }
            FrameToken rejected{};
            NOVA_REQUIRE(Pump(target) == Status::Reentrant);
            NOVA_REQUIRE(Bind(target, {this, Prepare, Publish}) == Status::Reentrant);
            NOVA_REQUIRE(BeginFrame(target, {10000}, rejected) == Status::Reentrant && rejected == FrameToken{});
            const FrameToken candidate{target, published.frameId + 1};
            FrameReport report{};
            NOVA_REQUIRE(DispatchFrame(target, candidate, {}) == Status::Reentrant);
            NOVA_REQUIRE(EndFrame(target, candidate, report) == Status::Reentrant && !report.closed);
            NOVA_REQUIRE(Release(target) == Status::Reentrant);
        }
        nested = false;
    }

    static void Post(RequestToken& request) {
        if (request.serial) {
            NOVA_REQUIRE(PostCompletion(request, request.serial + 100) == Status::Ok);
            request = {};
        }
    }

    static Status Deliver(void* context, RequestToken request, uint64_t value) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_REQUIRE(host.delivered < 4 && host.requests[host.delivered] == request);
        NOVA_REQUIRE(value == request.serial + 100 && host.published.frameId == host.games + 1);
        NOVA_REQUIRE(host.published.runtime == request.runtime && host.delivered == host.settled);
        ++host.delivered;
        return Status::Ok;
    }

    static void Settle(void* context, RequestToken request, Status status) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_REQUIRE(status == Status::Ok && host.settled < host.delivered);
        NOVA_REQUIRE(host.requests[host.settled] == request);
        ++host.settled;
    }

    static void Key(void* context, const InputEdge& edge) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_REQUIRE(edge.kind == InputKind::Press && edge.code == 7 && host.published.frameId == 2);
        ++host.keys;
    }

    static Status Game(void* context, const FrameView& view) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_REQUIRE(view.token == host.published && host.settled == host.delivered);
        NOVA_REQUIRE(RouteInput(view.token, {&host, nullptr, Key}) == Status::Ok);
        host.played = view;
        ++host.games;
        return Status::Ok;
    }

    void Play(uint64_t time, uint64_t elapsed, uint64_t frameId) {
        FrameReport report{};
        NOVA_REQUIRE(RunHeadlessFrame(runtime, {time}, {this, Game}, report) == Status::Ok);
        NOVA_REQUIRE(report.closed && report.entered && !report.submitted && report.firstError == Status::Ok);
        NOVA_REQUIRE(report.token == played.token && report.token.frameId == frameId);
        NOVA_REQUIRE(played.monotonicNs == time && played.elapsedNs == elapsed);
        CheckState(runtime, RuntimeState::Ready);
    }
};

void Shutdown(Host& host) {
    const FrameMaintenance table{&host, Host::Prepare, Host::Publish};
    const unsigned pumps = host.pumps;
    const unsigned attempts = host.attempts;
    const FrameToken published = host.published;
    NOVA_REQUIRE(RequestStop(host.runtime) == Status::Ok);
    CheckState(host.runtime, RuntimeState::Stopping, true);
    NOVA_REQUIRE(Bind(host.runtime, table) == Status::Conflict);
    NOVA_REQUIRE(Release(host.runtime) == Status::Pending && Pump(host.runtime) == Status::Ok);
    CheckState(host.runtime, RuntimeState::Stopped, true);
    NOVA_REQUIRE(Bind(host.runtime, table) == Status::Conflict);
    NOVA_REQUIRE(Pump(host.runtime) == Status::Ok && Release(host.runtime) == Status::Ok);
    NOVA_REQUIRE(Bind(host.runtime, table) == Status::Stale);
    NOVA_REQUIRE(host.pumps == pumps && host.attempts == attempts && host.published == published);
}

Status AsyncStart(void*, RuntimeToken, Stage stage) noexcept {
    return stage == Stage::Start ? Status::Pending : Status::Ok;
}

void Binding() {
    Host a{Create({nullptr, AsyncStart})};
    Host b{Create()};
    a.peer = b.runtime;
    FrameMaintenance table{&a, Host::Prepare, Host::Publish};
    NOVA_REQUIRE(Bind(a.runtime, table) == Status::Conflict);
    NOVA_REQUIRE(Start(a.runtime) == Status::Pending && Start(b.runtime) == Status::Ok);
    NOVA_REQUIRE(Bind(a.runtime, table) == Status::Conflict && Pump(a.runtime) == Status::Ok);
    NOVA_REQUIRE(Bind({}, table) == Status::Stale);
    NOVA_REQUIRE(BindMaintenance(a.runtime, kMaintenanceVersion + 1, sizeof(table), &table) == Status::Incompatible);
    NOVA_REQUIRE(BindMaintenance(a.runtime, kMaintenanceVersion, sizeof(table) - 1, &table) == Status::Invalid);
    NOVA_REQUIRE(BindMaintenance(a.runtime, kMaintenanceVersion, sizeof(table) + 1, &table) == Status::Invalid);
    NOVA_REQUIRE(BindMaintenance(a.runtime, kMaintenanceVersion, sizeof(table), nullptr) == Status::Invalid);
    NOVA_REQUIRE(Bind(a.runtime, {&a, nullptr, Host::Publish}) == Status::Invalid);
    NOVA_REQUIRE(Bind(a.runtime, {&a, Host::Prepare, nullptr}) == Status::Invalid);
    NOVA_REQUIRE(Pump(a.runtime) == Status::Ok && !a.pumps && !a.attempts);
    NOVA_REQUIRE(Bind(a.runtime, table) == Status::Ok);
    table.context = &b;
    NOVA_REQUIRE(Bind(a.runtime, table) == Status::Conflict);
    table = {};
    NOVA_REQUIRE(Pump(a.runtime) == Status::Ok && a.pumps == 1 && !a.published.frameId);
    FrameToken peerFrame{};
    NOVA_REQUIRE(BeginFrame(b.runtime, {1}, peerFrame) == Status::Ok && peerFrame.frameId == 1);
    NOVA_REQUIRE(Bind(b.runtime, {&b, Host::Prepare, Host::Publish}) == Status::Conflict);
    a.Play(10, 0, 1);
    NOVA_REQUIRE(a.attempts == 1 && !b.attempts && !b.pumps);

    // The rejected nested operations must leave the unbound peer usable.
    CheckState(b.runtime, RuntimeState::InFrame);
    FrameReport peerReport{};
    NOVA_REQUIRE(DispatchFrame(b.runtime, peerFrame, {}) == Status::Ok);
    NOVA_REQUIRE(EndFrame(b.runtime, peerFrame, peerReport) == Status::Ok && peerReport.closed);
    CheckState(b.runtime, RuntimeState::Ready);
    // The peer's first frame completed before its own binding was installed.
    b.published = peerReport.token;
    NOVA_REQUIRE(Bind(b.runtime, {&b, Host::Prepare, Host::Publish}) == Status::Ok);
    b.Play(2, 1, 2);
    Shutdown(a);
    b.Play(3, 1, 3);
    Shutdown(b);
}

void RetryAndCutoff() {
    Host host{Create()};
    const RuntimeToken runtime = host.runtime;
    NOVA_REQUIRE(Start(runtime) == Status::Ok);
    NOVA_REQUIRE(Bind(runtime, {&host, Host::Prepare, Host::Publish}) == Status::Ok);
    host.Play(100, 0, 1);
    NOVA_REQUIRE(SetFocus(runtime, true) == Status::Ok);
    InputState input{};
    uint64_t serial = 0;
    NOVA_REQUIRE(QueryInput(runtime, input) == Status::Ok && input.focused);
    NOVA_REQUIRE(QueueInput(runtime, {input.generation, InputKind::Press, 7}, serial) == Status::Ok && serial);
    for (RequestToken& request : host.requests) {
        NOVA_REQUIRE(BeginRequest(runtime, {&host, Host::Deliver, Host::Settle}, request) == Status::Ok);
    }
    RequestToken ready = host.requests[0];
    Host::Post(ready);
    host.postOnPrepare = host.requests[1];
    host.preparation = Status::Failed;
    FrameToken frame = host.published;
    NOVA_REQUIRE(BeginFrame(runtime, {9000}, frame) == Status::Failed && frame == FrameToken{});
    CheckState(runtime, RuntimeState::Ready);
    NOVA_REQUIRE(host.proposed.frameId == 2 && host.published.frameId == 1 && host.attempts == 2);
    FrameReport rejected{};
    NOVA_REQUIRE(EndFrame(runtime, host.proposed, rejected) == Status::Stale && !rejected.closed);
    NOVA_REQUIRE(BeginFrame(runtime, {99}, frame) == Status::Invalid);
    NOVA_REQUIRE(BeginFrame(runtime, {101, false}, frame) == Status::Unavailable);
    NOVA_REQUIRE(host.attempts == 2 && !host.delivered && !host.settled && !host.keys && host.games == 1);
    InputReceipt receipt{};
    NOVA_REQUIRE(TakeInputReceipt(runtime, receipt) == Status::Pending);

    // The earlier two posts survive rejection. The next two cross the cutoff
    // during this accepted frame and cannot enter its dispatch.
    host.preparation = Status::Pending;
    host.postOnPrepare = host.requests[2];
    host.postOnPublish = host.requests[3];
    host.Play(140, 40, 2);
    NOVA_REQUIRE(host.delivered == 2 && host.settled == 2 && host.keys == 1 && host.games == 2);
    NOVA_REQUIRE(TakeInputReceipt(runtime, receipt) == Status::Ok && receipt.serial == serial);
    NOVA_REQUIRE(receipt.frame == host.published && receipt.result == InputResult::Game);
    NOVA_REQUIRE(TakeInputReceipt(runtime, receipt) == Status::Pending);
    host.preparation = Status::Conflict;
    NOVA_REQUIRE(BeginFrame(runtime, {150}, frame) == Status::Conflict && frame == FrameToken{});
    NOVA_REQUIRE(host.delivered == 2 && host.settled == 2 && host.published.frameId == 2);
    host.preparation = Status::Ok;
    host.Play(155, 15, 3);
    NOVA_REQUIRE(host.delivered == 4 && host.settled == 4 && host.keys == 1 && host.games == 3);
    NOVA_REQUIRE(TakeInputReceipt(runtime, receipt) == Status::Pending);
    NOVA_REQUIRE(SetSuspended(runtime, true) == Status::Ok);
    NOVA_REQUIRE(BeginFrame(runtime, {500}, frame) == Status::Unavailable && host.attempts == 5);
    host.preparation = Status::Pending;
    NOVA_REQUIRE(Pump(runtime) == Status::Pending && host.proposed.frameId == 0);
    host.preparation = Status::Failed;
    NOVA_REQUIRE(Pump(runtime) == Status::Failed && host.proposed.frameId == 0);
    host.preparation = Status::Ok;
    NOVA_REQUIRE(Pump(runtime) == Status::Ok && host.proposed.frameId == 0);
    NOVA_REQUIRE(host.pumps == 3 && host.attempts == 5 && host.published.frameId == 3 && host.games == 3);
    NOVA_REQUIRE(SetSuspended(runtime, false) == Status::Ok);
    host.preparation = Status::Failed;
    NOVA_REQUIRE(BeginFrame(runtime, {700}, frame) == Status::Failed && frame == FrameToken{});
    host.preparation = Status::Ok;
    host.Play(720, 0, 4);
    NOVA_REQUIRE(host.attempts == 7 && host.keys == 1 && host.delivered == 4 && host.settled == 4);
    Shutdown(host);
}

Status FailSubmit(void*, FrameToken) noexcept {
    return Status::Failed;
}

void RetryDiagnostics() {
    Host host{Create()};
    const RuntimeToken runtime = host.runtime;
    NOVA_REQUIRE(Start(runtime) == Status::Ok);
    NOVA_REQUIRE(Bind(runtime, {&host, Host::Prepare, Host::Publish}) == Status::Ok);
    FrameToken frame{};
    FrameReport report{};
    NOVA_REQUIRE(BeginFrame(runtime, {10}, frame) == Status::Ok);
    NOVA_REQUIRE(DispatchFrame(runtime, frame, {&host, Host::Game, FailSubmit}) == Status::Ok);
    NOVA_REQUIRE(EndFrame(runtime, frame, report) == Status::Failed && report.closed && !report.submitted);
    // A rejected candidate must leave the last accepted frame and its diagnostics intact.
    constexpr Status kErrors[]{Status::Unsupported,  Status::Unavailable, Status::Invalid,   Status::Stale,
                               Status::Capacity,     Status::Conflict,    Status::Cancelled, Status::Failed,
                               Status::Incompatible, Status::WrongThread, Status::Reentrant};
    for (Status result : kErrors) {
        host.preparation = result;
        NOVA_REQUIRE(Pump(runtime) == result);
        NOVA_REQUIRE(BeginFrame(runtime, {1000}, frame) == result && frame == FrameToken{});
        CheckState(runtime, RuntimeState::Ready);
        RuntimeFailures failures{};
        NOVA_REQUIRE(QueryFailures(runtime, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
        NOVA_REQUIRE(failures.first.point == FailurePoint::None && failures.lastFrame.point == FailurePoint::Submit);
        NOVA_REQUIRE(failures.lastFrame.status == Status::Failed && failures.lastFrame.frameId == 1);
        NOVA_REQUIRE(host.published.frameId == 1 && host.games == 1);
    }
    NOVA_REQUIRE(host.attempts == 12 && host.pumps == 11);
    host.preparation = Status::Ok;
    host.Play(20, 10, 2);
    Shutdown(host);
}

void Cancelled(void* context, RequestToken request, Status result) noexcept {
    Host& host = *static_cast<Host*>(context);
    NOVA_REQUIRE(result == Status::Cancelled && request == host.requests[0]);
    CheckState(request.runtime, RuntimeState::Stopping, true);
    ++host.settled;
}

void StopDuring(StopAt where, bool pump, Status result) {
    Host host{Create()};
    host.stop = where;
    host.preparation = result;
    const RuntimeToken runtime = host.runtime;
    NOVA_REQUIRE(Start(runtime) == Status::Ok);
    NOVA_REQUIRE(Bind(runtime, {&host, Host::Prepare, Host::Publish}) == Status::Ok);
    NOVA_REQUIRE(BeginRequest(runtime, {&host, Host::Deliver, Cancelled}, host.requests[0]) == Status::Ok);
    NOVA_REQUIRE(PostCompletion(host.requests[0], host.requests[0].serial + 100) == Status::Ok);
    FrameToken frame{};
    if (where == StopAt::Prepare) {
        const Status stopped = pump ? Pump(runtime) : BeginFrame(runtime, {1}, frame);
        NOVA_REQUIRE(stopped == Status::Cancelled && frame == FrameToken{} && !host.published.frameId);
        NOVA_REQUIRE(host.pumps == (pump ? 1u : 0u) && host.attempts == (pump ? 0u : 1u));
    } else {
        NOVA_REQUIRE(BeginFrame(runtime, {1}, frame) == Status::Ok && frame == host.published && frame.frameId == 1);
        CheckState(runtime, RuntimeState::InFrame, true);
        NOVA_REQUIRE(Pump(runtime) == Status::Conflict && Release(runtime) == Status::Pending);
        NOVA_REQUIRE(DispatchFrame(runtime, frame, {&host, Host::Game}) == Status::Cancelled);
        FrameReport report{};
        NOVA_REQUIRE(EndFrame(runtime, frame, report) == Status::Cancelled && report.closed);
        NOVA_REQUIRE(report.token == frame && !report.entered && !report.submitted);
        NOVA_REQUIRE(EndFrame(runtime, frame, report) == Status::Stale && host.attempts == 1);
    }
    NOVA_REQUIRE(!host.games && !host.delivered && !host.settled);
    CheckState(runtime, RuntimeState::Stopping, true);
    Shutdown(host);
    NOVA_REQUIRE(host.settled == 1 && !host.delivered);
    NOVA_REQUIRE(PostCompletion(host.requests[0], 0) == Status::Stale);
}
} // namespace

int main() {
    Binding();
    RetryAndCutoff();
    RetryDiagnostics();
    constexpr Status kStatuses[]{Status::Failed, Status::Pending, Status::Ok};
    for (Status status : kStatuses) {
        StopDuring(StopAt::Prepare, true, status);
        StopDuring(StopAt::Prepare, false, status);
        if (status != Status::Failed) {
            StopDuring(StopAt::Publish, false, status);
        }
    }
    puts("hooks=ok");
    return 0;
}
