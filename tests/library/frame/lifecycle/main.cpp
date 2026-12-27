#include "fixture.hpp"
#include <nova/frame.hpp>

#include <stdio.h>

nova::Status RunPrivateUpdate(bool fail, unsigned& writes, unsigned& releases, unsigned& caught) noexcept;

namespace {
using namespace nova;
using namespace nova::sample;

#define CHECK(condition)                                                                                              \
    do {                                                                                                              \
        if (!(condition)) {                                                                                           \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                     \
            return false;                                                                                             \
        }                                                                                                             \
    } while (false)

enum class Case { Normal, FailB, StopInit, FailInit, FailPoll, FailDelivery, ThrowGame, StopGame, FailSubmit };

struct App {
    ServicePair pair{};
    RuntimeToken token{};
    Case scenario = Case::Normal;
    bool live = false;
    unsigned starts = 0;
    unsigned cleanups = 0;
    unsigned cancels = 0;
    unsigned drains = 0;
    unsigned deliveries = 0;
    unsigned settlements = 0;
    unsigned cancelled = 0;
    unsigned keys = 0;
    unsigned writes = 0;
    unsigned unwound = 0;
    unsigned caught = 0;
    unsigned submits = 0;
};

Status Lifecycle(void* context, RuntimeToken token, Stage stage, bool& owns) noexcept {
    App& app = *static_cast<App*>(context);
    if (!app.pair.liveA || !app.pair.liveB || app.token != token) {
        return Status::Conflict;
    }
    const bool failCleanup = app.scenario == Case::ThrowGame;
    switch (stage) {
        case Stage::Start:
            ++app.starts;
            owns = true;
            app.live = true;
            if (!app.pair.events.Push(Event::EnterApp)) {
                return Status::Capacity;
            }
            if (app.scenario == Case::StopInit) {
                return RequestStop(token);
            }
            if (app.scenario == Case::FailPoll) {
                return Status::Pending;
            }
            return app.scenario == Case::FailInit ? Status::Failed : Status::Ok;
        case Stage::Poll:
            return Status::Failed;
        case Stage::Cancel:
            ++app.cancels;
            return failCleanup ? Status::Conflict : Status::Ok;
        case Stage::Drain:
            ++app.drains;
            return failCleanup && app.drains <= 2 ? Status::Unavailable : Status::Ok;
        case Stage::Cleanup:
            ++app.cleanups;
            if (!app.live || !owns || !app.pair.events.Push(Event::CleanupApp)) {
                return Status::Failed;
            }
            app.live = false;
            return failCleanup ? Status::Invalid : Status::Ok;
    }
    return Status::Invalid;
}

bool Create(App& app, Case scenario) {
    app.scenario = scenario;
    app.pair.failB = scenario == Case::FailB;
    CHECK(app.pair.Create(app.token, &app, Lifecycle) == Status::Ok);
    RuntimeFailures untouched{};
    untouched.first.frameId = 37;
    CHECK(QueryFailures(app.token, kFailureVersion + 1, sizeof(untouched), &untouched) == Status::Incompatible);
    CHECK(QueryFailures(app.token, kFailureVersion, sizeof(untouched) - 1, &untouched) == Status::Invalid);
    CHECK(QueryFailures(app.token, kFailureVersion, sizeof(untouched), nullptr) == Status::Invalid);
    CHECK(untouched.first.frameId == 37);
    return true;
}

bool Inspect(const App& app, RuntimeFailures& failures) {
    CHECK(QueryFailures(app.token, kFailureVersion, sizeof(failures), &failures) == Status::Ok);
    CHECK(failures.token == app.token);
    return true;
}

bool Retire(App& app) {
    RuntimeInfo info{};
    CHECK(QueryRuntime(app.token, info) == Status::Ok && info.state == RuntimeState::Stopped);
    CHECK(RequestStop(app.token) == Status::Ok && Pump(app.token) == Status::Ok);
    const unsigned entered = app.scenario == Case::FailB ? 0u : 1u;
    CHECK(!app.live && app.starts == entered && app.cancels == entered && app.cleanups == entered);
    CHECK(!app.pair.liveA && !app.pair.liveB && app.pair.cancelCount == 1);
    CHECK(app.pair.releasedA == 1 && app.pair.releasedB == 1);
    CHECK(entered ? app.pair.events.Matches(kStopInApp) : app.pair.events.Matches(kFailB));
    CHECK(Release(app.token) == Status::Ok && Release(app.token) == Status::Stale);
    RuntimeFailures old{};
    old.drainErrors = 101;
    CHECK(QueryFailures(app.token, kFailureVersion, sizeof(old), &old) == Status::Stale && old.drainErrors == 101);
    return true;
}

bool CheckInit(Case scenario) {
    App app{};
    CHECK(Create(app, scenario));
    const bool stopping = scenario == Case::StopInit;
    const bool poll = scenario == Case::FailPoll;
    const Status expected = stopping ? Status::Ok : Status::Failed;
    const Status start = Start(app.token);
    if (poll) {
        CHECK(start == Status::Pending && Pump(app.token) == Status::Failed);
    } else {
        CHECK(start == expected);
    }
    CHECK(app.pair.liveA && app.pair.liveB && !app.cleanups);
    CHECK(Release(app.token) == Status::Pending);
    FrameToken rejected{};
    CHECK(BeginFrame(app.token, {1}, rejected) == Status::Conflict && !rejected.frameId);
    CHECK(Pump(app.token) == Status::Ok);
    RuntimeFailures failures{};
    CHECK(Inspect(app, failures) && failures.first.status == expected);
    const FailurePoint point = poll ? FailurePoint::Poll : FailurePoint::Start;
    CHECK(failures.first.point == (stopping ? FailurePoint::None : point));
    modules::ServiceReport report{};
    CHECK(app.pair.services.Inspect(app.token, report) == Status::Ok);
    const uint64_t failed = scenario == Case::FailB ? kServiceB : kApplication;
    CHECK(report.firstFailure == (stopping ? 0 : failed));
    CHECK(Retire(app));
    printf("Init case=%u appCleanup=%u moduleCleanup=B,A\n", static_cast<unsigned>(scenario), app.cleanups);
    return true;
}

bool CheckTimeout() {
    App app{};
    CHECK(Create(app, Case::Normal) && Start(app.token) == Status::Ok);
    app.pair.pendingDrains = 2;
    CHECK(RequestStop(app.token) == Status::Ok);
    // This host permits two event-loop turns before reporting outstanding
    // ownership. Expiry never authorizes releasing another service's storage.
    constexpr unsigned kTurnLimit = 2;
    for (unsigned turn = 0; turn < kTurnLimit; ++turn) {
        CHECK(Pump(app.token) == Status::Pending);
        CHECK(Release(app.token) == Status::Pending);
    }
    modules::ServiceReport report{};
    CHECK(app.pair.services.Inspect(app.token, report) == Status::Ok && report.waiting == kServiceB);
    CHECK(app.live && app.pair.liveA && app.pair.liveB && !app.cleanups && app.pair.drainCount == kTurnLimit);
    uint32_t required = 0;
    modules::ServiceOwner owners[3]{};
    CHECK(app.pair.services.InspectOwners(app.token, owners, 2, required) == Status::Capacity);
    CHECK(required == 3 && !owners[0].id && !owners[1].id && !owners[2].id);
    CHECK(app.pair.services.InspectOwners(app.token, owners, 3, required) == Status::Ok && required == 3);
    // B is delaying the drain. A has not yet had a turn. The application
    // confirmed its drain but still needs the modules during final cleanup.
    CHECK(owners[0].id == kServiceA && owners[0].owns && owners[0].pendingDrain);
    CHECK(owners[1].id == kServiceB && owners[1].owns && owners[1].pendingDrain);
    CHECK(owners[2].id == kApplication && owners[2].owns && !owners[2].pendingDrain);
    printf("Host timeout after %u turns: runtime=%u/%u waiting on service=%llu, owners=A/B/app pending=A/B\n",
           kTurnLimit, app.token.id, app.token.generation, static_cast<unsigned long long>(report.waiting));
    CHECK(Pump(app.token) == Status::Ok && app.pair.services.Inspect(app.token, report) == Status::Ok);
    CHECK(!report.waiting && app.drains == 1 && app.pair.drainCount == kTurnLimit + 1);
    CHECK(app.pair.services.InspectOwners(app.token, nullptr, 0, required) == Status::Ok && required == 0);
    CHECK(Retire(app));
    CHECK(app.pair.services.InspectOwners(app.token, owners, 3, required) == Status::Stale);
    return true;
}

Status Deliver(void* context, RequestToken, uint64_t) noexcept {
    App& app = *static_cast<App*>(context);
    ++app.deliveries;
    return app.scenario == Case::FailDelivery ? Status::Failed : Status::Ok;
}

void Settle(void* context, RequestToken, Status status) noexcept {
    App& app = *static_cast<App*>(context);
    ++app.settlements;
    if (status == Status::Cancelled) {
        ++app.cancelled;
    }
}

void Key(void* context, const InputEdge&) noexcept {
    ++static_cast<App*>(context)->keys;
}

Status Game(void* context, const FrameView& view) noexcept {
    App& app = *static_cast<App*>(context);
    if (!app.live || app.deliveries != 1 || app.settlements != 1 ||
        RouteInput(view.token, {context, nullptr, Key}) != Status::Ok) {
        return Status::Conflict;
    }
    const Status update = RunPrivateUpdate(app.scenario == Case::ThrowGame, app.writes, app.unwound, app.caught);
    if (app.scenario == Case::StopGame) {
        return RequestStop(app.token);
    }
    return update;
}

Status Submit(void* context, FrameToken) noexcept {
    App& app = *static_cast<App*>(context);
    ++app.submits;
    return app.scenario == Case::FailSubmit ? Status::Unavailable : Status::Ok;
}

bool CheckFrameFailure(Case scenario, RequestToken& oldRequest) {
    App app{};
    CHECK(Create(app, scenario) && Start(app.token) == Status::Ok);
    CHECK(SetFocus(app.token, true) == Status::Ok);
    InputState state{};
    uint64_t serial = 0;
    CHECK(QueryInput(app.token, state) == Status::Ok);
    CHECK(QueueInput(app.token, {state.generation, InputKind::Press, 5}, serial) == Status::Ok);
    const CompletionSink sink{&app, Deliver, Settle};
    RequestToken first{};
    CHECK(BeginRequest(app.token, sink, first) == Status::Ok && PostCompletion(first, 7) == Status::Ok);
    CHECK(BeginRequest(app.token, sink, oldRequest) == Status::Ok);
    FrameToken token{};
    CHECK(BeginFrame(app.token, {5, false}, token) == Status::Unavailable && !token.frameId);
    CHECK(!app.keys && !app.deliveries && !app.writes);
    CHECK(BeginFrame(app.token, {8}, token) == Status::Ok && token.frameId == 1);
    CHECK(PostCompletion(oldRequest, 8) == Status::Ok);
    const bool delivery = scenario == Case::FailDelivery;
    const bool stop = scenario == Case::StopGame;
    const bool throwing = scenario == Case::ThrowGame;
    const FrameWork work{&app, Game, Submit};
    CHECK(DispatchFrame(app.token, token, work) == (stop ? Status::Ok : Status::Failed));
    CHECK(app.live && !app.cleanups && !app.submits);
    FrameReport report{};
    CHECK(EndFrame(app.token, token, report) == (stop ? Status::Cancelled : Status::Failed));
    CHECK(report.closed && report.entered == !delivery && !report.submitted);
    CHECK(EndFrame(app.token, token, report) == Status::Stale);
    InputReceipt receipt{};
    CHECK(TakeInputReceipt(app.token, receipt) == Status::Ok && receipt.serial == serial && receipt.frame == token);
    CHECK(receipt.result == (delivery ? InputResult::Cancelled : InputResult::Game));
    CHECK(TakeInputReceipt(app.token, receipt) == Status::Pending);
    if (throwing) {
        CHECK(Pump(app.token) == Status::Unavailable && Pump(app.token) == Status::Unavailable);
        CHECK(app.live && !app.cleanups && Release(app.token) == Status::Pending);
        CHECK(Pump(app.token) == Status::Conflict);
    } else {
        CHECK(Pump(app.token) == Status::Ok);
    }
    RuntimeFailures failures{};
    CHECK(Inspect(app, failures));
    if (stop) {
        CHECK(failures.first.point == FailurePoint::None);
    } else {
        const FailurePoint point = delivery ? FailurePoint::Delivery : FailurePoint::Game;
        CHECK(failures.first.point == point && failures.first.status == Status::Failed);
        CHECK(failures.first.frameId == 1 && failures.first.request == (delivery ? first.serial : 0));
        CHECK(failures.lastFrame.point == point && failures.lastFrame.frameId == 1);
    }
    if (throwing) {
        CHECK(failures.cancel == Status::Conflict && failures.drain == Status::Unavailable);
        CHECK(failures.cleanup == Status::Invalid && failures.drainErrors == 2 && !failures.drainOverflow);
    }
    CHECK(Retire(app));
    CHECK(app.deliveries == 1 && app.settlements == 2 && app.cancelled == 1 && !app.submits);
    CHECK(app.keys == (delivery ? 0u : 1u) && app.writes == app.keys && app.unwound == app.writes);
    CHECK(app.caught == (throwing ? 1u : 0u));
    printf("Frame case=%u writes=%u unwound=%u caught=%u cancelled=%u submits=%u drainErrors=%u\n",
           static_cast<unsigned>(scenario), app.writes, app.unwound, app.caught, app.cancelled,
           app.submits, failures.drainErrors);
    return true;
}

bool CheckRecovery(RequestToken old) {
    App app{};
    CHECK(Create(app, Case::FailSubmit) && Start(app.token) == Status::Ok);
    CHECK(app.token.id == old.runtime.id && app.token.generation != old.runtime.generation);
    RequestToken current{};
    CHECK(BeginRequest(app.token, {&app, Deliver, Settle}, current) == Status::Ok);
    CHECK(PostCompletion(old, 9) == Status::Stale && PostCompletion(old, 10) == Status::Stale);
    CHECK(PostCompletion(current, 11) == Status::Ok);
    const FrameWork work{&app, Game, Submit};
    FrameToken frame{};
    FrameReport report{};
    CHECK(BeginFrame(app.token, {10}, frame) == Status::Ok && frame.frameId == 1);
    CHECK(DispatchFrame(app.token, frame, work) == Status::Ok);
    CHECK(EndFrame(app.token, frame, report) == Status::Unavailable && report.closed && !report.submitted);
    RuntimeFailures failures{};
    CHECK(Inspect(app, failures) && failures.first.point == FailurePoint::None);
    CHECK(failures.lastFrame.point == FailurePoint::Submit && failures.lastFrame.status == Status::Unavailable);
    CHECK(failures.lastFrame.frameId == 1 && app.writes == 1 && app.submits == 1);
    CHECK(BeginFrame(app.token, {9}, frame) == Status::Invalid);
    CHECK(Inspect(app, failures) && failures.lastFrame.point == FailurePoint::Submit);
    app.scenario = Case::Normal;
    CHECK(BeginFrame(app.token, {12}, frame) == Status::Ok && frame.frameId == 2);
    CHECK(Inspect(app, failures) && failures.lastFrame.point == FailurePoint::None);
    CHECK(DispatchFrame(app.token, frame, work) == Status::Ok);
    CHECK(EndFrame(app.token, frame, report) == Status::Ok && report.submitted && report.closed);
    CHECK(RequestStop(app.token) == Status::Ok && Pump(app.token) == Status::Ok && Retire(app));
    CHECK(app.deliveries == 1 && app.settlements == 1 && app.writes == 2 && app.submits == 2);
    CHECK(app.unwound == 2 && !app.caught);
    printf("New generation: stale posts rejected twice, failed submit on frame 1, successful submit on frame 2\n");
    return true;
}
} // namespace

int main() {
    RequestToken old{};
    const bool passed = CheckInit(Case::FailB) && CheckInit(Case::StopInit) && CheckInit(Case::FailInit) &&
                        CheckInit(Case::FailPoll) && CheckTimeout() && CheckFrameFailure(Case::FailDelivery, old) &&
                        CheckFrameFailure(Case::StopGame, old) && CheckFrameFailure(Case::ThrowGame, old) &&
                        CheckRecovery(old);
    return passed ? 0 : 1;
}
