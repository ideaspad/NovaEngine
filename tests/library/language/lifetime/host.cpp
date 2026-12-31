#include <nova/coreclr.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <locale.h>
#include <stdint.h>
#include <stdio.h>

#ifndef NDEBUG
#error Build the lifetime host in Release for measurements
#endif

namespace {
using namespace nova;

constexpr uint32_t kSessionCount = 4;

struct Host {
    NovaLangGame game{};
    RuntimeToken runtime{};
    NovaLangScope first{};
    uint64_t registrations[kSessionCount]{};
    LARGE_INTEGER frequency{};
    uint32_t loads = 0;
    uint32_t sessions = 0;
    uint32_t releases = 0;
    uint32_t errors = 0;

    bool Check(bool success, const char* operation) noexcept {
        if (!success) {
            ++errors;
            fprintf(stderr, "Host failure at %s (loads=%u sessions=%u)\n", operation, loads, sessions);
        }
        return success;
    }
};

bool IsLive(void*, uint32_t slot, uint32_t generation) noexcept {
    return (slot == 7 && generation == 2) || (slot == 9 && generation == 4);
}

bool MatchesBuild(const wchar_t* supplied) noexcept {
    for (size_t i = 0; i < sizeof(NOVA_LANG_BUILD_ID); ++i) {
        if (supplied[i] != static_cast<wchar_t>(NOVA_LANG_BUILD_ID[i])) {
            return false;
        }
    }
    return true;
}

bool LoadEntry(Host& host, const coreclr::Config& config, bool missing, bool keep) noexcept {
    coreclr::Config request = config;
    request.methodName = missing ? L"MissingEntry" : L"Enter";
    NovaLangGame candidate{};
    LARGE_INTEGER start{};
    LARGE_INTEGER end{};
    if (!host.Check(QueryPerformanceCounter(&start) != 0, "clock start")) {
        return false;
    }
    const coreclr::Result result = coreclr::Load(request, candidate);
    const BOOL timed = QueryPerformanceCounter(&end);
    ++host.loads;
    const bool empty = !candidate.version && !candidate.bytes && !candidate.api && !candidate.start &&
                       !candidate.frame && !candidate.stop && !candidate.deliver && !candidate.settle;
    printf("HLOAD attempt=%u name=%s status=%u stage=%u detail=%d empty=%d ticks=%lld frequency=%lld\n", host.loads,
           missing ? "MissingEntry" : "Enter", result.status, static_cast<unsigned>(result.stage), result.detail, empty,
           end.QuadPart - start.QuadPart, host.frequency.QuadPart);
    fflush(stdout);
    if (!host.Check(timed && end.QuadPart >= start.QuadPart, "clock end")) {
        return false;
    }
    if (missing) {
        return host.Check(result.status == NOVA_LANG_UNAVAILABLE && result.stage == coreclr::Stage::Lookup &&
                              result.detail && empty,
                          "missing entry");
    }
    if (!host.Check(result.status == NOVA_LANG_OK && result.stage == coreclr::Stage::None && !result.detail &&
                        candidate.version == NOVA_LANG_VERSION && candidate.bytes == sizeof(candidate) &&
                        candidate.api && candidate.start && candidate.frame && candidate.stop && candidate.deliver &&
                        candidate.settle,
                    "load entry")) {
        return false;
    }
    if (keep) {
        host.game = candidate;
    }
    return true;
}

struct Session {
    Host& host;
    NovaLangScope scope{};
    FrameReport report{};
    RuntimeFailures failures{};
    uint32_t starts = 0;
    uint32_t frames = 0;
    uint32_t stops = 0;
    bool deliveryStopped = false;
    bool detached = false;
    bool released = false;
};

Status GameFrame(void* context, const FrameView& view) noexcept {
    Session& session = *static_cast<Session*>(context);
    Host& host = session.host;
    NovaLangScope frame{};
    const uint32_t entered = language::EnterFrame(session.scope, view, frame);
    if (!host.Check(entered == NOVA_LANG_OK, "enter frame")) {
        return language::ToRuntime(entered);
    }
    // A rejected second enter must leave this frame and its output intact.
    NovaLangScope duplicate{};
    const uint32_t repeated = language::EnterFrame(session.scope, view, duplicate);
    host.Check(repeated == NOVA_LANG_REENTRANT && !duplicate.id && !duplicate.generation && !duplicate.registration &&
                   !duplicate.frameId,
               "duplicate frame");
    ++session.frames;
    const uint32_t result = host.game.frame(&frame, view.monotonicNs, view.elapsedNs);
    const uint32_t left = language::LeaveFrame(frame);
    host.Check(result == NOVA_LANG_OK && left == NOVA_LANG_OK, "managed frame and leave");
    printf("HFRAME slot=%u frameId=%llu repeated=%u status=%u leave=%u\n", host.sessions, view.token.frameId, repeated,
           result, left);
    fflush(stdout);
    return language::ToRuntime(result != NOVA_LANG_OK ? result : left);
}

void Disconnect(Session& session) noexcept {
    Host& host = session.host;
    uint32_t quiet = language::Quiesce(session.scope);
    if (quiet == NOVA_LANG_PENDING) {
        // The caller has unwound all callbacks and owns no asynchronous lifecycle hooks.
        host.Check(Pump(host.runtime) == Status::Ok, "settlement pump");
        quiet = language::Quiesce(session.scope);
    }
    if (!host.Check(quiet == NOVA_LANG_OK, "quiesce")) {
        return;
    }
    if (session.starts) {
        ++session.stops;
        host.Check(host.game.stop(&session.scope) == NOVA_LANG_OK, "game stop");
    }
    session.detached = language::Detach(session.scope) == NOVA_LANG_OK;
    host.Check(session.detached && !session.scope.id && !session.scope.generation && !session.scope.registration &&
                   !session.scope.frameId,
               "detach");
}

void InspectAndRetire(Session& session, bool retire) noexcept {
    Host& host = session.host;
    const RuntimeToken token = host.runtime;
    if (!token.id || session.scope.registration) {
        return; // An outstanding registration still owns its runtime.
    }
    if (retire) {
        if (!session.deliveryStopped) {
            host.Check(RequestStop(token) == Status::Ok, "request stop");
        }
        host.Check(Pump(token) == Status::Ok, "stop pump");
    }
    RuntimeInfo info{};
    const RuntimeState expected = retire ? RuntimeState::Stopped : RuntimeState::Ready;
    const bool ready = QueryRuntime(token, info) == Status::Ok && info.token == token && info.state == expected;
    host.Check(ready && info.firstError == Status::Ok && info.cleanupError == Status::Ok, "runtime state");
    RuntimeFailures& f = session.failures;
    host.Check(QueryFailures(token, kFailureVersion, sizeof(f), &f) == Status::Ok && f.token == token &&
                   f.first.point == FailurePoint::None && f.first.status == Status::Ok &&
                   f.lastFrame.point == FailurePoint::None && f.lastFrame.status == Status::Ok &&
                   f.cancel == Status::Ok && f.drain == Status::Ok && f.cleanup == Status::Ok && !f.drainErrors &&
                   !f.drainOverflow,
               "runtime failures");
    if (retire && ready) {
        session.released = Release(token) == Status::Ok;
        if (session.released) {
            ++host.releases;
        }
        host.Check(session.released && QueryRuntime(token, info) == Status::Stale, "release");
    }
}

void RunFrame(Session& session) noexcept {
    Host& host = session.host;
    FrameReport& report = session.report;
    const Status result = RunHeadlessFrame(host.runtime, {100, true}, {&session, GameFrame}, report);
    host.Check(report.closed && !report.submitted && report.token.runtime == host.runtime && report.token.frameId == 1,
               "frame closure");
    if (host.sessions != 4) {
        host.Check(result == Status::Ok && report.entered && report.firstError == Status::Ok && session.frames == 1,
                   "headless frame");
        return;
    }

    // Delivery requested shutdown. Check the state before the host touches the stop path.
    RuntimeInfo info{};
    const bool stopping = QueryRuntime(host.runtime, info) == Status::Ok && info.token == host.runtime &&
                          info.state == RuntimeState::Stopping;
    session.deliveryStopped = info.stopRequested && stopping;
    printf("HSTOP slot=%u result=%u frameStatus=%u entered=%d closed=%d submitted=%d requested=%d stopping=%d\n",
           host.sessions, static_cast<unsigned>(result), static_cast<unsigned>(report.firstError), report.entered,
           report.closed, report.submitted, info.stopRequested, stopping);
    fflush(stdout);
    host.Check(result == Status::Cancelled && report.firstError == Status::Cancelled && !report.entered &&
                   !session.frames && session.deliveryStopped,
               "stop from delivery");
}

bool RunSession(Host& host) noexcept {
    const uint32_t slot = ++host.sessions;
    Session session{host};
    const RuntimeToken previous = host.runtime;
    if (slot != 2) {
        host.runtime = {};
        const RuntimeConfig config{};
        if (!host.Check(CreateRuntime(kRuntimeVersion, sizeof(config), &config, host.runtime) == Status::Ok,
                        "create")) {
            return false;
        }
        host.Check(Start(host.runtime) == Status::Ok && SetFocus(host.runtime, true) == Status::Ok, "start and focus");
    }
    const RuntimeToken token = host.runtime;
    if (slot != 1) {
        host.Check(token.id == previous.id && (token.generation == previous.generation) == (slot == 2),
                   "runtime generation");
    }
    RuntimeInfo info{};
    host.Check(QueryRuntime(token, info) == Status::Ok && info.token == token && info.state == RuntimeState::Ready &&
                   !info.stopRequested,
               "ready");
    const language::HostHooks hooks{nullptr, IsLive, host.game.deliver, host.game.settle};
    uint64_t registration = 0;
    if (!host.errors &&
        host.Check(language::Attach(token, host.game.api, hooks, session.scope) == NOVA_LANG_OK, "attach")) {
        registration = session.scope.registration;
        host.Check(registration && !session.scope.frameId && session.scope.id == token.id &&
                       session.scope.generation == token.generation,
                   "session identity");
        for (uint32_t i = 0; i + 1 < slot; ++i) {
            host.Check(registration != host.registrations[i], "reused registration");
        }
        host.registrations[slot - 1] = registration;
        if (slot == 1) {
            host.first = session.scope;
        } else {
            // Keep only a value from the old owner. The stale close cannot revoke the current registration.
            const uint32_t stale = language::Quiesce(host.first);
            host.Check(stale == NOVA_LANG_STALE && token.id == host.first.id &&
                           (token.generation == host.first.generation) == (slot == 2) &&
                           registration != host.first.registration,
                       "stale owner");
            printf("HSTALE slot=%u quiesce=%u\n", slot, stale);
            fflush(stdout);
        }
        if (!host.errors) {
            ++session.starts;
            host.Check(host.game.start(&session.scope) == NOVA_LANG_OK, "game start");
        }
        // Slot 1 cancels its posted request synchronously during managed start.
        if (!host.errors && slot != 1) {
            RunFrame(session);
        }
        Disconnect(session);
    }
    InspectAndRetire(session, slot != 1 || host.errors);
    printf("HSESSION slot=%u id=%u generation=%u registration=%llu starts=%u frames=%u closed=%d stops=%u "
           "detached=%d released=%d first=%u errors=%u\n",
           slot, token.id, token.generation, registration, session.starts, session.frames, session.report.closed,
           session.stops, session.detached, session.released, static_cast<unsigned>(session.failures.first.point),
           host.errors);
    fflush(stdout);
    return host.errors == 0;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    // hostfxr writes wide paths through the test process's CRT to its trace file.
    if (!setlocale(LC_CTYPE, ".UTF8")) {
        fprintf(stderr, "UTF-8 loader tracing unavailable\n");
        return 2;
    }
    Host host{};
    wchar_t round[3]{};
    if (argc != 5 || !MatchesBuild(argv[4]) || GetEnvironmentVariableW(L"NOVA_LIFETIME_ROUND", round, 3) != 1 ||
        round[0] < L'1' || round[0] > L'3' || GetEnvironmentVariableW(L"NOVA_LIFETIME_DIR", nullptr, 0) <= 1 ||
        !QueryPerformanceFrequency(&host.frequency) || host.frequency.QuadPart <= 0) {
        fprintf(stderr, "Expected hostfxr, runtimeconfig, game, build ID, lifetime round and output directory\n");
        return 2;
    }
    const nova::coreclr::Config config{argv[1], argv[2],           argv[3], L"Nova.Sample.Game, Game",
                                       nullptr, NOVA_LANG_BUILD_ID};
    if (!LoadEntry(host, config, false, false) || !LoadEntry(host, config, true, false) ||
        !LoadEntry(host, config, false, true)) {
        return 3;
    }
    for (unsigned i = 0; i < kSessionCount; ++i) {
        if (!RunSession(host)) {
            return 4;
        }
    }
    host.game = {};
    // The last entry checks managed weak references without starting another session.
    if (!LoadEntry(host, config, false, false)) {
        return 5;
    }
    host.Check(host.loads == 4 && host.sessions == kSessionCount && host.releases == 3, "lifetime totals");
    printf("HFINAL pid=%lu round=%u loads=%u sessions=%u releases=%u errors=%u\n", GetCurrentProcessId(),
           static_cast<unsigned>(round[0] - L'0'), host.loads, host.sessions, host.releases, host.errors);
    fflush(stdout);
    return host.errors ? 6 : 0;
}
