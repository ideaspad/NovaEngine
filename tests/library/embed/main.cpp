#include <nova/runtime.hpp>

#include <stdio.h>
#include <stdlib.h>
#if defined(_WIN32)
#include <thread>
#endif

namespace {
using namespace nova;

void Check(bool passed, const char* condition, int line) {
    if (!passed) {
        fprintf(stderr, "main.cpp(%d) failed: %s\n", line, condition);
        exit(1);
    }
}
#define NOVA_CHECK(expr) Check((expr), #expr, __LINE__)

struct Count {
    int live = 0;
    int peak = 0;

    void Add() {
        ++live;
        if (live > peak) {
            peak = live;
        }
    }

    void Drop() {
        NOVA_CHECK(live > 0);
        --live;
    }
};

// Counts belong to the external host. They do not measure the library's internals.
struct Totals {
    Count instances;
    Count subscriptions;
    Count requests;
    Count allocations;

    void Report(const char* test) const {
        printf("%s host initial/peak/final instances=0/%d/%d subscriptions=0/%d/%d requests=0/%d/%d "
               "allocations=0/%d/%d\n", test, instances.peak, instances.live, subscriptions.peak,
               subscriptions.live, requests.peak, requests.live, allocations.peak, allocations.live);
        NOVA_CHECK(!instances.live && !subscriptions.live && !requests.live && !allocations.live);
    }
};

struct Host {
    Totals& totals;
    RuntimeToken token{};
    Status startup = Status::Ok;
    bool borrowed = false;
    bool stopInside = false;
    int starts = 0;
    int cancels = 0;
    int cleanups = 0;
    int* storage = nullptr;
    bool pending = false;

    static Status Lifecycle(void* context, RuntimeToken id, Stage stage) noexcept {
        Host& host = *static_cast<Host*>(context);
        NOVA_CHECK(host.token == id);
        Totals& t = host.totals;
        switch (stage) {
        case Stage::Start:
            NOVA_CHECK(++host.starts == 1);
            host.storage = static_cast<int*>(malloc(sizeof(int)));
            NOVA_CHECK(host.storage != nullptr);
            *host.storage = 42;
            t.allocations.Add();
            t.subscriptions.Add();
            NOVA_CHECK(Pump(id) == Status::Reentrant);
            if (host.stopInside) {
                NOVA_CHECK(RequestStop(id) == Status::Ok);
                NOVA_CHECK(host.cleanups == 0);
            }
            if (host.startup == Status::Pending) {
                host.pending = true;
                t.requests.Add();
            }
            return host.startup;
        case Stage::Poll:
            NOVA_CHECK(host.pending);
            host.pending = false;
            t.requests.Drop();
            return Status::Ok;
        case Stage::Cancel:
            NOVA_CHECK(++host.cancels == 1);
            if (host.pending) {
                host.pending = false;
                t.requests.Drop();
            }
            t.subscriptions.Drop();
            return Status::Ok;
        case Stage::Drain:
            NOVA_CHECK(host.cancels == 1);
            return host.borrowed ? Status::Pending : Status::Ok;
        case Stage::Cleanup:
            NOVA_CHECK(host.cancels == 1 && !host.borrowed && ++host.cleanups == 1);
            free(host.storage);
            host.storage = nullptr;
            t.allocations.Drop();
            return Status::Ok;
        }
        return Status::Failed;
    }

    RuntimeInfo Inspect(RuntimeState expected) const {
        RuntimeInfo info{};
        NOVA_CHECK(QueryRuntime(token, info) == Status::Ok);
        NOVA_CHECK(info.token == token && info.state == expected);
        return info;
    }

    void Create() {
        const RuntimeConfig config{this, Lifecycle};
        NOVA_CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, token) == Status::Ok);
        totals.instances.Add();
        Inspect(RuntimeState::Created);
    }

    void Close() {
        NOVA_CHECK(RequestStop(token) == Status::Ok);
        NOVA_CHECK(RequestStop(token) == Status::Ok);
        NOVA_CHECK(Pump(token) == Status::Ok);
        Inspect(RuntimeState::Stopped);
        NOVA_CHECK(RequestStop(token) == Status::Ok);
        NOVA_CHECK(cleanups == starts && cancels == starts);
        NOVA_CHECK(Release(token) == Status::Ok);
        totals.instances.Drop();
        RuntimeInfo info{};
        NOVA_CHECK(QueryRuntime(token, info) == Status::Stale);
        NOVA_CHECK(Release(token) == Status::Stale);
    }
};

void TestIsolation() {
    Totals totals{};
    Host a{totals};
    Host b{totals};
    a.Create();
    b.Create();
    NOVA_CHECK(a.token != b.token);
    printf("A=%u/%u B=%u/%u\n", a.token.id, a.token.generation, b.token.id, b.token.generation);
    NOVA_CHECK(Release(a.token) == Status::Pending);
#if defined(_WIN32)
    std::thread wrongThread([id = a.token] {
        NOVA_CHECK(Start(id) == Status::WrongThread);
    });
    wrongThread.join();
#endif
    NOVA_CHECK(Start(a.token) == Status::Ok);
    NOVA_CHECK(Start(a.token) == Status::Conflict);
    a.Inspect(RuntimeState::Ready);
    b.startup = Status::Pending;
    NOVA_CHECK(Start(b.token) == Status::Pending);
    b.Inspect(RuntimeState::Starting);
    NOVA_CHECK(Pump(b.token) == Status::Ok);
    b.Inspect(RuntimeState::Ready);
    NOVA_CHECK(Release(a.token) == Status::Pending);
    a.Close();
    Host replacement{totals};
    replacement.Create();
    NOVA_CHECK(a.token.id == replacement.token.id && a.token.generation != replacement.token.generation);
    RuntimeInfo info{};
    NOVA_CHECK(QueryRuntime(a.token, info) == Status::Stale && info.token == a.token);
    NOVA_CHECK(RequestStop(a.token) == Status::Stale);
    NOVA_CHECK(Start(replacement.token) == Status::Ok);
    b.Inspect(RuntimeState::Ready);
    replacement.Close();
    b.Close();
    totals.Report("V01");
}

void TestPrefix() {
    Totals totals{};
    Host host{totals};
    const RuntimeConfig config{&host, Host::Lifecycle};
    NOVA_CHECK(RuntimeVersion() == kRuntimeVersion);
    RuntimeToken out{1, 1};
    NOVA_CHECK(CreateRuntime(kRuntimeVersion + 1, sizeof(config), &config, out) == Status::Incompatible);
    NOVA_CHECK(out == RuntimeToken{} && !host.starts);
    totals.Report("bad-version");
    Host versionRetry{totals};
    versionRetry.Create();
    // This is a fresh process. Neither rejected prefix may consume a slot generation.
    NOVA_CHECK(versionRetry.token.generation == 1);
    NOVA_CHECK(Start(versionRetry.token) == Status::Ok);
    versionRetry.Close();
    totals.Report("version-retry");
    totals = {};
    out = {1, 1};
    NOVA_CHECK(CreateRuntime(kRuntimeVersion, sizeof(config) - 1, &config, out) == Status::Invalid);
    NOVA_CHECK(out == RuntimeToken{} && !host.starts);
    totals.Report("bad-size");
    host.Create();
    NOVA_CHECK(host.token.id == versionRetry.token.id && host.token.generation == versionRetry.token.generation + 1);
    NOVA_CHECK(Start(host.token) == Status::Ok);
    host.Close();
    totals.Report("prefix-retry");
}

void TestStop(Status startup, bool borrowed, bool stopInside, const char* name) {
    Totals totals{};
    Host host{totals};
    host.startup = startup;
    host.borrowed = borrowed;
    host.stopInside = stopInside;
    host.Create();
    const Status result = Start(host.token);
    if (stopInside) {
        NOVA_CHECK(result == Status::Ok);
        host.Inspect(RuntimeState::Stopping);
    } else {
        NOVA_CHECK(result == startup);
    }
    if (startup == Status::Failed) {
        const RuntimeInfo info = host.Inspect(RuntimeState::Stopping);
        NOVA_CHECK(info.firstError == Status::Failed && info.failedStage == Stage::Start);
    }
    if (borrowed) {
        NOVA_CHECK(RequestStop(host.token) == Status::Ok);
        NOVA_CHECK(Pump(host.token) == Status::Pending);
        NOVA_CHECK(Pump(host.token) == Status::Pending);
        NOVA_CHECK(Release(host.token) == Status::Pending);
        NOVA_CHECK(host.cancels == 1 && !host.cleanups && *host.storage == 42);
        host.borrowed = false;
    }
    host.Close();
    totals.Report(name);
    Host retry{totals};
    retry.Create();
    NOVA_CHECK(Start(retry.token) == Status::Ok);
    retry.Close();
    totals.Report("retry");
}

void TestCapacity() {
    Totals totals{};
    RuntimeToken ids[kRuntimeCapacity]{};
    const RuntimeConfig config{};
    for (RuntimeToken& id : ids) {
        NOVA_CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, id) == Status::Ok);
        totals.instances.Add();
    }
    RuntimeToken extra{};
    NOVA_CHECK(CreateRuntime(kRuntimeVersion, sizeof(config), &config, extra) == Status::Capacity);
    NOVA_CHECK(extra == RuntimeToken{});
    for (RuntimeToken id : ids) {
        NOVA_CHECK(Start(id) == Status::Ok);
        RuntimeInfo info{};
        NOVA_CHECK(QueryRuntime(id, info) == Status::Ok && info.state == RuntimeState::Ready);
        NOVA_CHECK(RequestStop(id) == Status::Ok);
        NOVA_CHECK(Pump(id) == Status::Ok);
        NOVA_CHECK(Release(id) == Status::Ok);
        totals.instances.Drop();
    }
    Host retry{totals};
    retry.Create();
    retry.Close();
    totals.Report("capacity");
}
} // namespace

int main() {
    TestPrefix();
    TestIsolation();
    TestStop(nova::Status::Failed, false, false, "startup-failure");
    TestStop(nova::Status::Pending, false, false, "cancel-startup");
    TestStop(nova::Status::Ok, true, false, "borrowed");
    TestStop(nova::Status::Ok, false, true, "stop-inside");
    TestCapacity();
    return 0;
}
