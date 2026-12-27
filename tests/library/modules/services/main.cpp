#include "fixture.hpp"

#include <stdio.h>

namespace {

using namespace nova;
using namespace nova::modules;
using namespace nova::sample;

#define CHECK(expr)                                                  \
    do {                                                             \
        if (!(expr)) {                                               \
            fprintf(stderr, "failure %d: %s\n", __LINE__, #expr);   \
            return false;                                            \
        }                                                            \
    } while (false)

struct Probe {
    uint32_t starts = 0;
    uint32_t cancels = 0;
    uint32_t drains = 0;
    uint32_t releases = 0;
    bool acquire = true;
    bool fail = false;
    bool interrupt = false;
    bool cleanupErrors = false;
    Status nested = Status::Ok;
};

Status Record(void* context, RuntimeToken token, Stage stage, bool& owns) noexcept {
    Probe& probe = *static_cast<Probe*>(context);
    switch (stage) {
        case Stage::Start:
            ++probe.starts;
            owns = probe.acquire;
            if (probe.interrupt) {
                probe.nested = Pump(token);
                return RequestStop(token);
            }
            return probe.fail ? Status::Failed : Status::Ok;
        case Stage::Cancel:
            ++probe.cancels;
            return Status::Pending;
        case Stage::Drain:
            ++probe.drains;
            return probe.cleanupErrors && probe.drains == 1 ? Status::Unavailable : Status::Ok;
        case Stage::Cleanup:
            ++probe.releases;
            return probe.cleanupErrors ? Status::Invalid : Status::Ok;
        default:
            return Status::Conflict;
    }
}

bool ValidateGraph() {
    ServiceSet set;
    ServicePath path{};
    RuntimeToken token{};
    Probe probe{};
    Service cycle[] = {
        {kServiceA, &kServiceB, 1, &probe, Record},
        {kServiceB, &kServiceA, 1, &probe, Record}
    };
    CHECK(set.Create(cycle, 2, path, token) == Status::Conflict);
    CHECK(path.count == 3 && path.ids[0] == 1 && path.ids[1] == 2 && path.ids[2] == 1);
    CHECK(set.Create(cycle, 1, path, token) == Status::Unavailable);
    CHECK(path.count == 2 && path.ids[0] == 1 && path.ids[1] == 2);
    cycle[1].id = 1;
    CHECK(set.Create(cycle, 2, path, token) == Status::Conflict);
    CHECK(set.Create(nullptr, 1, path, token) == Status::Invalid);
    CHECK(set.Create(cycle, kServiceCapacity + 1, path, token) == Status::Capacity);
    CHECK(probe.starts == 0 && token == RuntimeToken{});

    Service chain[kServiceCapacity]{};
    for (uint32_t i = 0; i < kServiceCapacity; ++i) {
        chain[i] = {i + 1, i + 1 < kServiceCapacity ? &chain[i + 1].id : nullptr,
                    i + 1 < kServiceCapacity ? 1U : 0U, &probe, Record};
    }
    CHECK(set.Create(chain, kServiceCapacity, path, token) == Status::Ok && path.count == 0);
    const RuntimeToken copy = token;
    CHECK(set.Create(nullptr, 0, path, token) == Status::Conflict && token == copy);
    CHECK(Start(token) == Status::Ok && probe.starts == kServiceCapacity);
    CHECK(RequestStop(token) == Status::Ok && Pump(token) == Status::Ok);
    CHECK(probe.releases == kServiceCapacity && probe.cancels == kServiceCapacity);
    RuntimeToken other{};
    CHECK(set.Create(nullptr, 0, path, other) == Status::Conflict);
    CHECK(Release(token) == Status::Ok);
    CHECK(set.Create(nullptr, 0, path, other) == Status::Ok);
    CHECK(Start(other) == Status::Ok && RequestStop(other) == Status::Ok);
    CHECK(Pump(other) == Status::Ok && Release(other) == Status::Ok);
    puts("wait graph rejected before allocation; capacity and zero-service restart passed");
    return true;
}

bool CheckFailureAndRestart() {
    ServicePair failed{};
    failed.failB = true;
    failed.pendingDrains = 1;
    ServicePair healthy{};
    RuntimeToken a{};
    RuntimeToken b{};
    CHECK(failed.Create(a) == Status::Ok && healthy.Create(b) == Status::Ok);
    CHECK(Start(b) == Status::Ok);
    CHECK(Start(a) == Status::Failed && failed.liveA && failed.liveB);
    CHECK(failed.services.Query(a, kServiceB) == Status::Failed);
    CHECK(failed.services.Query(a, kServiceA) == Status::Failed);
    CHECK(failed.services.Query(a, 99) == Status::Unsupported);
    CHECK(healthy.services.Query(b, kServiceA) == Status::Ok);
    CHECK(failed.services.Query(b, kServiceA) == Status::Stale);
    CHECK(RequestStop(a) == Status::Ok && RequestStop(a) == Status::Ok);
    CHECK(Pump(a) == Status::Pending && failed.liveA && failed.liveB);
    ServiceReport report{};
    CHECK(failed.services.Inspect(a, report) == Status::Ok);
    CHECK(report.waiting == kServiceB && report.firstFailure == kServiceB);
    CHECK(Release(a) == Status::Pending && RequestStop(a) == Status::Ok);
    CHECK(Pump(a) == Status::Ok && Pump(a) == Status::Ok);
    CHECK(failed.cancelCount == 1 && failed.drainCount == 2);
    CHECK(failed.releasedA == 1 && failed.releasedB == 1 && !failed.liveA && !failed.liveB);
    CHECK(failed.events.Matches(kFailB));
    CHECK(healthy.services.Query(b, kServiceB) == Status::Ok && healthy.liveA && healthy.liveB);
    CHECK(Release(a) == Status::Ok);

    failed.failB = false;
    failed.pendingB = true;
    failed.events = {};
    RuntimeToken fresh{};
    CHECK(failed.Create(fresh) == Status::Ok && fresh != a);
    CHECK(Start(fresh) == Status::Pending && Pump(fresh) == Status::Pending);
    CHECK(failed.services.Query(fresh, kServiceA) == Status::Pending);
    CHECK(failed.services.CheckCompletion(a, kServiceB) == Status::Stale);
    CHECK(failed.services.CheckCompletion(fresh, kServiceA) == Status::Stale);
    CHECK(failed.services.CheckCompletion(fresh, kServiceB) == Status::Ok);
    failed.pendingB = false;
    CHECK(Pump(fresh) == Status::Ok && failed.services.Query(fresh, kServiceA) == Status::Ok);
    CHECK(failed.services.CheckCompletion(fresh, kServiceB) == Status::Stale);
    CHECK(RequestStop(fresh) == Status::Ok && Pump(fresh) == Status::Ok);
    CHECK(Release(fresh) == Status::Ok && failed.releasedA == 2 && failed.releasedB == 2);
    CHECK(RequestStop(b) == Status::Ok && Pump(b) == Status::Ok && Release(b) == Status::Ok);
    puts("partial acquisition, reverse cleanup, held drain, multi-instance and stale completion passed");
    return true;
}

bool CheckOwners() {
    ServicePair pair{};
    pair.pendingDrains = 1;
    Probe app{};
    RuntimeToken token{};
    CHECK(pair.Create(token, &app, Record) == Status::Ok);
    uint32_t required = 99;
    CHECK(pair.services.InspectOwners(token, nullptr, 0, required) == Status::Ok && required == 0);
    CHECK(Start(token) == Status::Ok);
    ServiceOwner owners[4]{{90}, {91}, {92}, {93}};
    CHECK(pair.services.InspectOwners(token, nullptr, 0, required) == Status::Capacity && required == 3);
    CHECK(pair.services.InspectOwners(token, owners, 2, required) == Status::Capacity && required == 3);
    CHECK(owners[0].id == 90 && owners[1].id == 91 && owners[2].id == 92);
    required = 99;
    CHECK(pair.services.InspectOwners(token, nullptr, 3, required) == Status::Invalid && required == 99);
    CHECK(pair.services.InspectOwners(token, owners, 3, required) == Status::Ok && required == 3);
    CHECK(!owners[0].pendingDrain && !owners[1].pendingDrain && !owners[2].pendingDrain);
    CHECK(RequestStop(token) == Status::Ok && Pump(token) == Status::Pending);
    ServiceReport report{};
    CHECK(pair.services.Inspect(token, report) == Status::Ok && report.waiting == kServiceB);
    CHECK(pair.services.InspectOwners(token, owners, 3, required) == Status::Ok && required == 3);
    CHECK(owners[0].id == kServiceA && owners[0].owns && owners[0].pendingDrain);
    CHECK(owners[1].id == kServiceB && owners[1].owns && owners[1].pendingDrain);
    CHECK(owners[2].id == kApplication && owners[2].owns && !owners[2].pendingDrain);
    CHECK(owners[3].id == 93 && app.drains == 1 && !app.releases);
    CHECK(Pump(token) == Status::Ok && app.drains == 1 && app.releases == 1);
    CHECK(pair.services.InspectOwners(token, nullptr, 0, required) == Status::Ok && required == 0);
    CHECK(Release(token) == Status::Ok);
    required = 77;
    CHECK(pair.services.InspectOwners(token, owners, 3, required) == Status::Stale && required == 77);
    puts("owner snapshot: A/B await drain, only B blocked, app drained and still owned, stopped count=0");
    return true;
}

bool CheckStopAndErrors() {
    Probe first{};
    first.interrupt = true;
    Probe second{};
    Service items[] = {
        {1, nullptr, 0, &first, Record},
        {2, &kServiceA, 1, &second, Record}
    };
    ServiceSet set;
    ServicePath path{};
    RuntimeToken token{};
    CHECK(set.Create(items, 2, path, token) == Status::Ok);
    CHECK(Start(token) == Status::Ok && first.nested == Status::Reentrant && second.starts == 0);
    CHECK(Pump(token) == Status::Ok && Release(token) == Status::Ok);
    CHECK(first.releases == 1 && !second.releases);

    first = {};
    first.cleanupErrors = true;
    second.fail = true;
    second.acquire = false;
    token = {};
    CHECK(set.Create(items, 2, path, token) == Status::Ok && Start(token) == Status::Failed);
    ServiceOwner owners[2]{};
    uint32_t required = 0;
    CHECK(set.InspectOwners(token, owners, 2, required) == Status::Ok && required == 2);
    CHECK(owners[1].id == 2 && !owners[1].owns && owners[1].pendingDrain);
    CHECK(Pump(token) == Status::Unavailable && !first.releases && !second.releases);
    CHECK(set.InspectOwners(token, owners, 2, required) == Status::Ok && required == 1);
    CHECK(owners[0].id == 1 && owners[0].owns && owners[0].pendingDrain);
    ServiceReport report{};
    CHECK(set.Inspect(token, report) == Status::Ok);
    CHECK(report.firstFailure == 2 && report.cleanupFailure == 1 && report.waiting == 1);
    CHECK(Pump(token) == Status::Unavailable);
    RuntimeInfo state{};
    CHECK(QueryRuntime(token, state) == Status::Ok && state.state == RuntimeState::Stopped);
    CHECK(state.firstError == Status::Failed && state.cleanupError == Status::Unavailable);
    CHECK(first.releases == 1 && !second.releases && second.drains == 1);
    CHECK(Release(token) == Status::Ok);

    ServicePair pair{};
    pair.pendingB = true;
    token = {};
    CHECK(pair.Create(token) == Status::Ok && Start(token) == Status::Pending);
    CHECK(RequestStop(token) == Status::Ok);
    CHECK(pair.services.CheckCompletion(token, kServiceB) == Status::Stale);
    CHECK(Pump(token) == Status::Ok && pair.events.Matches(kFailB));
    CHECK(Release(token) == Status::Ok);
    puts("stop during prepare, reentry, errors, no unowned cleanup and cancellation passed");
    return true;
}

} // namespace

int main() {
    return ValidateGraph() && CheckFailureAndRestart() && CheckOwners() && CheckStopAndErrors() ? 0 : 1;
}
