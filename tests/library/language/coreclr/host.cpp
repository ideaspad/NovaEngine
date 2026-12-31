#include <nova/coreclr.hpp>

#include <locale.h>
#include <stdint.h>
#include <stdio.h>
#include <wchar.h>

namespace {
using namespace nova;

struct Application {
    NovaLangGame game{};
    RuntimeToken runtime{};
    NovaLangScope session{};
    FrameReport report{};
    RuntimeFailures failures{};
    uint32_t starts = 0;
    uint32_t frames = 0;
    uint32_t stops = 0;
    bool detached = false;
    bool released = false;
};

// Only these entry methods in the test assembly have the NovaLangEntryFn signature.
// MissingEntry exercises lookup without invoking an incompatible function pointer.
bool IsTestEntry(const wchar_t* name) noexcept {
    return wcscmp(name, L"Enter") == 0 || wcscmp(name, L"BadTable") == 0 || wcscmp(name, L"ThrowStart") == 0 ||
           wcscmp(name, L"ThrowFrame") == 0 || wcscmp(name, L"MissingEntry") == 0;
}

bool ReadBuildId(const wchar_t* text, char (&out)[sizeof(NOVA_LANG_BUILD_ID)]) noexcept {
    for (size_t i = 0; i < sizeof(out) - 1; ++i) {
        const wchar_t c = text[i];
        if (!(c >= L'0' && c <= L'9') && !(c >= L'a' && c <= L'f') && !(c >= L'A' && c <= L'F')) {
            return false;
        }
        out[i] = static_cast<char>(c);
    }
    out[sizeof(out) - 1] = 0;
    return text[sizeof(out) - 1] == 0;
}

bool IsLive(void*, uint32_t slot, uint32_t generation) noexcept {
    // V04's caller-owned records. The transport itself has no game-specific live set.
    return (slot == 7 && generation == 2) || (slot == 9 && generation == 4);
}

Status GameFrame(void* context, const FrameView& view) noexcept {
    Application& app = *static_cast<Application*>(context);
    NovaLangScope frame{};
    const uint32_t entered = language::EnterFrame(app.session, view, frame);
    if (entered != NOVA_LANG_OK) {
        printf("DETAIL enter=%u\n", entered);
        return language::ToRuntime(entered);
    }
    ++app.frames;
    const uint32_t result = app.game.frame(&frame, view.monotonicNs, view.elapsedNs);
    const uint32_t left = language::LeaveFrame(frame);
    printf("DETAIL frameId=%llu frameStatus=%u leave=%u\n", view.token.frameId, result, left);
    fflush(stdout);
    return language::ToRuntime(result != NOVA_LANG_OK ? result : left);
}

int Run(Application& app) noexcept {
    const Status started = Start(app.runtime);
    if (started != Status::Ok || SetFocus(app.runtime, true) != Status::Ok) {
        return 4;
    }
    const language::HostHooks hooks{nullptr, IsLive, app.game.deliver, app.game.settle};
    const uint32_t attached = language::Attach(app.runtime, app.game.api, hooks, app.session);
    if (attached != NOVA_LANG_OK) {
        printf("DETAIL attach=%u\n", attached);
        return 4;
    }
    ++app.starts;
    const uint32_t start = app.game.start(&app.session);
    printf("DETAIL runtime=%u generation=%u registration=%llu startStatus=%u\n", app.runtime.id, app.runtime.generation,
           app.session.registration, start);
    // The managed console writes to the same pipe independently of the CRT buffer.
    fflush(stdout);
    if (start != NOVA_LANG_OK) {
        return 5;
    }
    // Use the same controlled first time sample as the native V04 consumer.
    const Status result = RunHeadlessFrame(app.runtime, {100, true}, {&app, GameFrame}, app.report);
    if (result != Status::Ok || !app.report.entered || !app.report.closed || app.report.submitted ||
        app.report.token.runtime != app.runtime || !app.report.token.frameId || app.frames != 1) {
        return 6;
    }
    return 0;
}

bool Disconnect(Application& app) noexcept {
    uint32_t quiet = language::Quiesce(app.session);
    if (quiet == NOVA_LANG_PENDING) {
        // We are outside all callbacks. In this host there are no asynchronous
        // lifecycle hooks, so a closed mailbox can settle in one stopping pump.
        const Status pumped = Pump(app.runtime);
        printf("DETAIL settlementPump=%u\n", static_cast<unsigned>(pumped));
        quiet = language::Quiesce(app.session);
    }
    if (quiet != NOVA_LANG_OK) {
        printf("DETAIL quiesce=%u\n", quiet);
        return false;
    }

    uint32_t stop = NOVA_LANG_OK;
    if (app.starts) {
        ++app.stops;
        stop = app.game.stop(&app.session);
    }
    const uint32_t detached = language::Detach(app.session);
    printf("DETAIL stopStatus=%u detachStatus=%u\n", stop, detached);
    app.detached = detached == NOVA_LANG_OK;
    if (app.detached) {
        app.game = {};
    }
    return stop == NOVA_LANG_OK && app.detached && !app.session.registration;
}

bool Close(Application& app) noexcept {
    const bool disconnected = !app.session.registration || Disconnect(app);
    const Status requested = RequestStop(app.runtime);
    const Status pumped = Pump(app.runtime);
    const Status queried = QueryFailures(app.runtime, kFailureVersion, sizeof(app.failures), &app.failures);
    const RuntimeFailures& errors = app.failures;
    printf("DETAIL requestStop=%u pump=%u query=%u firstStatus=%u failedFrame=%llu cancel=%u drain=%u cleanup=%u\n",
           static_cast<unsigned>(requested), static_cast<unsigned>(pumped), static_cast<unsigned>(queried),
           static_cast<unsigned>(errors.first.status), errors.first.frameId, static_cast<unsigned>(errors.cancel),
           static_cast<unsigned>(errors.drain), static_cast<unsigned>(errors.cleanup));

    // Detach retains ownership on conflict. Never retire its runtime underneath it.
    RuntimeInfo info{};
    if (app.session.registration || QueryRuntime(app.runtime, info) != Status::Ok ||
        info.state != RuntimeState::Stopped) {
        return false;
    }
    app.released = Release(app.runtime) == Status::Ok;
    return disconnected && requested == Status::Ok && pumped == Status::Ok && queried == Status::Ok &&
           errors.token == app.runtime && errors.cancel == Status::Ok && errors.drain == Status::Ok &&
           errors.cleanup == Status::Ok && app.released && QueryRuntime(app.runtime, info) == Status::Stale;
}

int Execute(Application& app, int argc, wchar_t** argv) noexcept {
    char buildId[sizeof(NOVA_LANG_BUILD_ID)]{};
    if (argc != 6 || !IsTestEntry(argv[4]) || !ReadBuildId(argv[5], buildId)) {
        fprintf(stderr, "Expected hostfxr.dll Game.runtimeconfig.json Game.dll entry buildId\n");
        return 2;
    }
    const coreclr::Config config{argv[1], argv[2], argv[3], L"Nova.Sample.Game, Game", argv[4], buildId};
    const coreclr::Result loaded = coreclr::Load(config, app.game);
    printf("HOST load=%u stage=%u detail=%d\n", loaded.status, static_cast<unsigned>(loaded.stage), loaded.detail);
    fflush(stdout);
    if (loaded.status != NOVA_LANG_OK) {
        const NovaLangGame& game = app.game;
        if (game.version || game.bytes || game.api || game.start || game.frame || game.stop || game.deliver ||
            game.settle) {
            fprintf(stderr, "Unexpected partial game table after failed load\n");
            return 4;
        }
        return 3;
    }
    const RuntimeConfig runtimeConfig{};
    if (CreateRuntime(kRuntimeVersion, sizeof(runtimeConfig), &runtimeConfig, app.runtime) != Status::Ok) {
        return 4;
    }
    const int result = Run(app);
    const bool closed = Close(app);
    if (!closed) {
        fprintf(stderr, "Incomplete host cleanup\n");
    }
    return result ? result : (closed && app.failures.first.point == FailurePoint::None ? 0 : 7);
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    // hostfxr writes wide paths through the test process's CRT to its trace file.
    if (!setlocale(LC_CTYPE, ".UTF8")) {
        fprintf(stderr, "UTF-8 loader tracing unavailable\n");
        return 2;
    }
    Application app{};
    const int result = Execute(app, argc, argv);
    printf("HOST start=%u frame=%u closed=%d stop=%u detached=%d released=%d first=%u\n", app.starts, app.frames,
           app.report.closed, app.stops, app.detached, app.released, static_cast<unsigned>(app.failures.first.point));
    return result;
}
