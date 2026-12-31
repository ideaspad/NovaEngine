#if defined(NOVA_DESKTOP_CORECLR)
#include <nova/coreclr.hpp>
#else
#include <nova/language_host.hpp>

bool BindNative(NovaLangGame& game) noexcept;
#endif

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <locale.h>
#include <stdio.h>
#include <wchar.h>

namespace {
using namespace nova;

struct Host {
    NovaLangGame game{};
    RuntimeToken runtime{};
    NovaLangScope session{};
    NovaLangRequest last{};
    uint64_t elapsed = 0;
    uint32_t command = 0;
    uint32_t edges = 0;
    uint32_t frames = 0;
};

bool IsVmLoaded() noexcept {
    return GetModuleHandleW(L"hostfxr.dll") || GetModuleHandleW(L"hostpolicy.dll") ||
           GetModuleHandleW(L"coreclr.dll") || GetModuleHandleW(L"clr.dll") || GetModuleHandleW(L"clrjit.dll") ||
           GetModuleHandleW(L"mscoree.dll");
}

bool UiConsumes(void*, const InputEdge& event) noexcept {
    return event.code == 1;
}

void Route(void* context, const InputEdge& event) noexcept {
    Host& host = *static_cast<Host*>(context);
    host.command = event.code;
    ++host.edges;
}

Status Play(void* context, const FrameView& view) noexcept {
    Host& host = *static_cast<Host*>(context);
    host.command = 0;
    host.edges = 0;
    host.elapsed = view.elapsedNs;
    ++host.frames;
    if (RouteInput(view.token, {context, UiConsumes, Route}) != Status::Ok || host.edges != 1) {
        return Status::Invalid;
    }
    NovaLangScope frame{};
    const uint32_t entered = language::EnterFrame(host.session, view, frame);
    if (entered != NOVA_LANG_OK) {
        return language::ToRuntime(entered);
    }
    // The routed action requests a value. Post a completion through the public SDK.
    // The request is observable by the game only after the next successful begin.
    const NovaLangApi& api = *host.game.api;
    NovaLangRequest request{};
    uint32_t status = api.beginRequest(&frame, &request);
    if (status == NOVA_LANG_OK) {
        host.last = request;
        status = api.postCompletion(&request, host.command);
    }
    if (status == NOVA_LANG_OK) {
        status = host.game.frame(&frame, view.monotonicNs, view.elapsedNs);
    }
    const uint32_t left = language::LeaveFrame(frame);
    return language::ToRuntime(left != NOVA_LANG_OK ? left : status);
}

bool Receipt(RuntimeToken runtime, uint64_t serial, uint64_t frameId, InputResult result) noexcept {
    InputReceipt actual{};
    return TakeInputReceipt(runtime, actual) == Status::Ok && actual.serial == serial &&
           actual.frame == FrameToken{runtime, frameId} && actual.result == result;
}

bool Suspend(RuntimeToken runtime, uint64_t now) noexcept {
    InputState input{};
    if (QueryInput(runtime, input) != Status::Ok || !input.focused) {
        return false;
    }
    const InputEdge retired{input.generation, InputKind::Press, 62, true};
    uint64_t serial = 0;
    FrameToken refused{};
    if (QueueInput(runtime, retired, serial) != Status::Ok || SetSuspended(runtime, true) != Status::Ok ||
        !Receipt(runtime, serial, 0, InputResult::Cancelled) || SetFocus(runtime, true) != Status::Unavailable ||
        BeginFrame(runtime, {now}, refused) != Status::Unavailable || refused.frameId || Pump(runtime) != Status::Ok ||
        SetSuspended(runtime, false) != Status::Ok || QueryInput(runtime, input) != Status::Ok || input.focused ||
        input.suspended || input.pressed || input.generation == retired.generation ||
        QueueInput(runtime, retired, serial) != Status::Unavailable || serial ||
        SetFocus(runtime, true) != Status::Ok || QueueInput(runtime, retired, serial) != Status::Stale || serial) {
        return false;
    }
    printf("RESUME before=%llu after=%llu\n", retired.generation, input.generation);
    return true;
}

bool Advance(Host& host, uint32_t code, uint64_t now, uint64_t expectedElapsed, bool failed) noexcept {
    const RuntimeToken runtime = host.runtime;
    InputState input{};
    uint64_t ui = 0;
    uint64_t game = 0;
    const uint64_t next = host.frames + 1;
    FrameToken refused{};
    if (QueryInput(runtime, input) != Status::Ok || !input.focused ||
        QueueInput(runtime, {input.generation, InputKind::Press, 1, true}, ui) != Status::Ok ||
        QueueInput(runtime, {input.generation, InputKind::Press, code, true}, game) != Status::Ok ||
        BeginFrame(runtime, {now, false}, refused) != Status::Unavailable || refused.frameId) {
        return false;
    }
    FrameReport report{};
    const Status status = RunHeadlessFrame(runtime, {now}, {&host, Play}, report);
    printf("STEP frame=%llu elapsed=%llu code=%u status=%u closed=%u submitted=%u\n", report.token.frameId,
           host.elapsed, host.command, static_cast<unsigned>(status), report.closed ? 1u : 0u,
           report.submitted ? 1u : 0u);
    const Status expected = failed ? Status::Failed : Status::Ok;
    InputReceipt empty{};
    return status == expected && report.firstError == expected && host.frames == next && host.command == code &&
           report.entered && report.closed && !report.submitted && report.token == FrameToken{runtime, next} &&
           host.elapsed == expectedElapsed && Receipt(runtime, ui, next, InputResult::Ui) &&
           Receipt(runtime, game, next, InputResult::Game) && TakeInputReceipt(runtime, empty) == Status::Pending;
}

bool Run(Host& host, uint32_t mode, const NovaLangRequest& retired) noexcept {
    if (Start(host.runtime) != Status::Ok || SetFocus(host.runtime, true) != Status::Ok) {
        return false;
    }
    const language::HostHooks hooks{nullptr, nullptr, host.game.deliver, host.game.settle};
    if (language::Attach(host.runtime, host.game.api, hooks, host.session) != NOVA_LANG_OK) {
        return false;
    }
    const uint32_t started = host.game.start(&host.session);
    printf("OPEN mode=%u id=%u generation=%u registration=%llu start=%u\n", mode, host.runtime.id,
           host.runtime.generation, host.session.registration, started);
    if (started != NOVA_LANG_OK || (retired.serial && host.game.api->postCompletion(&retired, 63) != NOVA_LANG_STALE)) {
        return false;
    }
    // Modes 0 and 2 consume opposite orders. Mode 1 throws after staging, with a request still pending.
    const bool inject = mode == 1;
    if (!Advance(host, inject ? 63 : (mode ? 9 : 8), 100, 0, false) || !Advance(host, mode ? 8 : 9, 120, 20, inject)) {
        return false;
    }
    if (inject) {
        FrameToken rejected{};
        return BeginFrame(host.runtime, {130}, rejected) == Status::Conflict && !rejected.frameId;
    }
    return Suspend(host.runtime, 130) && Advance(host, 10, 1000000, 0, false);
}

bool Close(Host& host, bool failed) noexcept {
    const RuntimeToken runtime = host.runtime;
    bool clean = true;
    if (host.session.registration) {
        uint32_t quiet = language::Quiesce(host.session);
        if (quiet == NOVA_LANG_PENDING) {
            if (Pump(runtime) != Status::Ok) {
                return false;
            }
            quiet = language::Quiesce(host.session);
        }
        if (quiet != NOVA_LANG_OK) {
            return false;
        }
        clean = host.game.stop(&host.session) == NOVA_LANG_OK;
        if (language::Detach(host.session) != NOVA_LANG_OK || host.session.registration) {
            return false;
        }
    }
    RuntimeInfo info{};
    RuntimeFailures errors{};
    if (RequestStop(runtime) != Status::Ok || Pump(runtime) != Status::Ok ||
        QueryFailures(runtime, kFailureVersion, sizeof(errors), &errors) != Status::Ok ||
        QueryRuntime(runtime, info) != Status::Ok || info.state != RuntimeState::Stopped ||
        Release(runtime) != Status::Ok || QueryRuntime(runtime, info) != Status::Stale) {
        return false;
    }
    printf("END first=%u status=%u frame=%llu released=1\n", static_cast<unsigned>(errors.first.point),
           static_cast<unsigned>(errors.first.status), errors.first.frameId);
    return clean && errors.token == runtime && errors.cancel == Status::Ok && errors.drain == Status::Ok &&
           errors.cleanup == Status::Ok && errors.first.point == (failed ? FailurePoint::Game : FailurePoint::None) &&
           errors.first.status == (failed ? Status::Failed : Status::Ok) && errors.first.frameId == (failed ? 2u : 0u);
}

int Exercise(const NovaLangGame& game) noexcept {
    const RuntimeConfig config{};
    NovaLangRequest retired{};
    for (uint32_t mode = 0; mode < 3; ++mode) {
        Host host{};
        host.game = game;
        if (CreateRuntime(kRuntimeVersion, sizeof(config), &config, host.runtime) != Status::Ok) {
            return 4;
        }
        const bool ran = Run(host, mode, retired);
        const bool closed = Close(host, mode == 1);
        if (!ran || !closed) {
            fprintf(stderr, "mode=%u run=%d close=%d\n", mode, ran, closed);
            return 5;
        }
        retired = host.last;
    }
    return 0;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
#if defined(NOVA_DESKTOP_CORECLR)
    // hostfxr writes wide paths through the test process's CRT to its trace file.
    if (!setlocale(LC_CTYPE, ".UTF8")) {
        fprintf(stderr, "UTF-8 loader tracing unavailable\n");
        return 2;
    }
#endif
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (IsVmLoaded()) {
        return 2;
    }
    NovaLangGame game{};
#if defined(NOVA_DESKTOP_CORECLR)
    if (argc != 5 || (wcscmp(argv[4], L"Enter") && wcscmp(argv[4], L"MissingEntry"))) {
        return 2;
    }
    const nova::coreclr::Config config{argv[1], argv[2],           argv[3], L"Desktop.Game, Desktop",
                                       argv[4], NOVA_LANG_BUILD_ID};
    const nova::coreclr::Result load = nova::coreclr::Load(config, game);
    printf("LOAD status=%u stage=%u detail=%d\n", load.status, static_cast<unsigned>(load.stage), load.detail);
    if (load.status != NOVA_LANG_OK) {
        return game.version || game.bytes || game.api || game.start || game.frame || game.stop || game.deliver ||
                       game.settle
                   ? 4
                   : 3;
    }
    constexpr bool kManaged = true;
#else
    static_cast<void>(argv);
    if (argc != 1 || !BindNative(game)) {
        return 2;
    }
    constexpr bool kManaged = false;
#endif
    const int result = Exercise(game);
    const bool loaded = IsVmLoaded();
    const bool clr = GetModuleHandleW(L"coreclr.dll") != nullptr;
    printf("TOTAL pid=%lu vm=%u coreclr=%u build=%s exit=%d\n", GetCurrentProcessId(), loaded ? 1u : 0u, clr ? 1u : 0u,
           NOVA_LANG_BUILD_ID, result);
    return result ? result : (loaded == kManaged && clr == kManaged ? 0 : 6);
}
