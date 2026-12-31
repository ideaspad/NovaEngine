#include "preview_bridge.hpp"

#include "coreclr_launcher.hpp"
#include "preview_surface.hpp"

#include <stdio.h>
#include <string.h>

#if !NOVA_LIBRARY_DEVELOPMENT || !NOVA_LIBRARY_MANAGED || NOVA_SHIPPING
#error The private source preview requires a managed development application.
#endif

namespace rfload {
namespace {
using nova::Status;
constexpr const char* kNames[] = {"INVALID", "OPEN",        "TICK",         "RELOAD", "DOWN",
                                  "UP",      "FAIL_UPLOAD", "FAIL_PRESENT", "STALE",  "CLOSE"};

struct Assets {
    nova::resources::ServiceConfig config{};
    bool owns = false;
};

Status Lifecycle(void* context, nova::RuntimeToken runtime, nova::Stage stage) noexcept {
    auto& assets = *static_cast<Assets*>(context);
    if (stage != nova::Stage::Start && !assets.owns) {
        return Status::Ok;
    }
    // The renderer needs a resource service. Source preview never mounts a delivery.
    return nova::resources::ResourceService(&assets.config, runtime, stage, assets.owns);
}

bool StartPreview(Preview& preview, Assets& assets, rfobs::HiddenWindow& window) noexcept {
    NovaLangGame table{};
    const nova::coreclr::Result loaded = nova::coreclr::LoadGame(table);
    if (loaded.status != NOVA_LANG_OK) {
        fprintf(stderr, "CoreCLR status=%u stage=%u detail=%d\n", loaded.status, static_cast<unsigned>(loaded.stage),
                loaded.detail);
        return false;
    }
    const nova::RuntimeConfig config{&assets, Lifecycle};
    return window.Open(kWidth, kHeight) &&
           nova::CreateRuntime(nova::kRuntimeVersion, sizeof(config), &config, preview.runtime) == Status::Ok &&
           nova::Start(preview.runtime) == Status::Ok && assets.owns && assets.config.store &&
           Open(window.Handle(), kWidth, kHeight, preview.runtime, *assets.config.store) &&
           nova::project::Attach(preview.game, preview.runtime, table) == Status::Ok &&
           nova::SetFocus(preview.runtime, true) == Status::Ok && window.Isolated();
}

bool StopPreview(Preview& preview, Assets& assets, rfobs::HiddenWindow& window) noexcept {
    if (!preview.runtime.id) {
        return window.Close();
    }
    bool ok = true;
    if (preview.game.session.registration) {
        const Status status = nova::project::Stop(preview.game);
        ok = status == Status::Ok || status == Status::Pending;
    }
    // Release all GPU readers before cancelling the empty store that backs this display.
    if (assets.config.store) {
        ok = Close() && ok;
    }
    if (nova::RequestStop(preview.runtime) != Status::Ok) {
        return false;
    }
    const ULONGLONG start = GetTickCount64();
    do {
        const Status status = nova::Pump(preview.runtime);
        nova::RuntimeInfo info{};
        if (nova::QueryRuntime(preview.runtime, info) != Status::Ok) {
            return false;
        }
        ok = (status == Status::Ok || status == Status::Pending) && window.Pump() && ok;
        if (preview.game.session.registration) {
            const Status stopped = nova::project::Stop(preview.game);
            ok = (stopped == Status::Ok || stopped == Status::Pending) && ok;
        }
        if (info.state == nova::RuntimeState::Stopped && !preview.game.session.registration) {
            return !assets.owns && !assets.config.store && info.cleanupError == Status::Ok &&
                   nova::Release(preview.runtime) == Status::Ok && window.Close() && ok;
        }
        Sleep(1);
    } while (GetTickCount64() - start < 30000);
    return false;
}

bool Number(const char*& cursor, uint64_t limit, uint64_t& number) noexcept {
    const char* begin = cursor;
    while (*cursor >= '0' && *cursor <= '9') {
        const uint64_t digit = static_cast<uint64_t>(*cursor - '0');
        if (digit > limit || number > (limit - digit) / 10) {
            return false;
        }
        number = number * 10 + digit;
        ++cursor;
    }
    return cursor != begin && (cursor - begin == 1 || *begin != '0');
}

bool Parse(const char* cursor, Request& request) noexcept {
    if (!Number(cursor, 9007199254740991ull, request.seq) || *cursor++ != ' ') {
        return false;
    }
    for (uint32_t i = 1; i <= static_cast<uint32_t>(Verb::Close); ++i) {
        const size_t length = strlen(kNames[i]);
        if (strncmp(cursor, kNames[i], length) || (cursor[length] && cursor[length] != ' ')) {
            continue;
        }
        request.verb = static_cast<Verb>(i);
        cursor += length;
        if (request.verb == Verb::Down || request.verb == Verb::Up) {
            uint64_t x = 0;
            uint64_t y = 0;
            if (*cursor++ != ' ' || !Number(cursor, kWidth - 1, x) || *cursor++ != ' ' ||
                !Number(cursor, kHeight - 1, y)) {
                return false;
            }
            request.x = static_cast<int>(x);
            request.y = static_cast<int>(y);
        }
        return !*cursor;
    }
    return false;
}

// A partial, non-ASCII or overlong line is never executed.
bool Read(Request& request) noexcept {
    char line[96]{};
    uint32_t length = 0;
    bool valid = true;
    for (;;) {
        const int ch = fgetc(stdin);
        if (ch == EOF) {
            return false;
        }
        if (ch == '\n') {
            if (!valid || !Parse(line, request)) {
                request.verb = Verb::Invalid;
            }
            return true;
        }
        if (ch < 32 || ch > 126 || length == sizeof(line) - 1) {
            valid = false;
        } else {
            line[length++] = static_cast<char>(ch);
        }
    }
}

bool Reply(const Preview& preview, const Request& request, const char* error = nullptr) noexcept {
    printf("RF_REPLY {\"session\":\"%s\",\"seq\":%llu,\"command\":\"%s\",\"ok\":%s,\"reason\":", preview.session,
           request.seq, Name(request.verb), error ? "false" : "true");
    if (error) {
        printf("\"%s\"}\n", error);
    } else {
        printf("null}\n");
    }
    return fflush(stdout) == 0 && !ferror(stdout);
}
} // namespace

const char* Name(Verb verb) noexcept {
    return kNames[static_cast<uint32_t>(verb)];
}

int Run(const char* session) noexcept {
    rfobs::HiddenWindow window;
    Preview preview{session};
    Assets assets{};
    bool ok = true;
    Request request{};
    uint64_t next = 1;
    while (ok) {
        request = {};
        if (!Read(request)) {
            ok = !ferror(stdin);
            break;
        }
        if (request.seq != next || request.verb == Verb::Invalid || (next == 1) != (request.verb == Verb::Open)) {
            ok = Reply(preview, request, "command");
            continue;
        }
        if (request.verb == Verb::Close) {
            break;
        }
        // The driver attaches this process to its diagnostic job before OPEN.
        // Include CoreCLR and device startup in the observed interval.
        if (request.verb == Verb::Open && !StartPreview(preview, assets, window)) {
            (void)Reply(preview, request, "startup");
            ok = false;
            break;
        }
        ++next;
        ok = Advance(preview, window, request);
        ok = Reply(preview, request, ok ? nullptr : "execution") && ok;
    }
    ok = StopPreview(preview, assets, window) && ok;
    if (request.verb == Verb::Close && request.seq == next && next > 1) {
        ok = Reply(preview, request, ok ? nullptr : "cleanup") && ok;
    }
    return ok ? 0 : 3;
}
} // namespace rfload

int main(int argc, char** argv) {
    if (argc != 2 || strlen(argv[1]) != 32 || strspn(argv[1], "0123456789abcdef") != 32 ||
        !SetEnvironmentVariableA("NOVA_PREVIEW_SESSION", argv[1])) {
        return 2;
    }
    return rfload::Run(argv[1]);
}
