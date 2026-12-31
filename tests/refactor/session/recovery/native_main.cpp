#include "capture.hpp"
#include "coreclr_launcher.hpp"
#include "hidden_window.hpp"
#include "packages.hpp"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace rfobs {
[[nodiscard]] nova::Status Recapture(nova::app::Application&, const char* session, const wchar_t* directory) noexcept;
}

namespace {
using nova::Status;
namespace app = nova::app;
constexpr int kWidth = 960;
constexpr int kHeight = 540;

bool ValidSession(const char* text) noexcept {
    return strlen(text) == 32 && strspn(text, "0123456789abcdef") == 32;
}

// The driver starts us in a fresh output directory. Resolve content relative to the executable.
bool SelectPackage() noexcept {
    wchar_t path[32768]{};
    const DWORD length = GetModuleFileNameW(nullptr, path, 32768);
    if (!length || length >= 32768) {
        return false;
    }
    wchar_t* last = wcsrchr(path, L'\\');
    if (!last) {
        return false;
    }
    last[1] = 0;
    return SetCurrentDirectoryW(path) != 0;
}

enum class Command : uint32_t { Open, Down, Up, Grant, Deny, Elapse, Recapture, Close, Invalid, End };
constexpr const char* kCommands[] = {"OPEN", "DOWN", "UP", "GRANT", "DENY", "ELAPSE", "RECAPTURE", "CLOSE", "INVALID"};

// A partial line must not perform an action after the parent closes its write end.
Command ReadCommand() noexcept {
    char line[32]{};
    uint32_t count = 0;
    bool invalid = false;
    for (;;) {
        const int ch = fgetc(stdin);
        if (ch == EOF) {
            return Command::End;
        }
        if (ch == '\n') {
            break;
        }
        if (ch < 'A' || ch > 'Z' || count >= sizeof(line) - 1) {
            invalid = true;
        } else {
            line[count++] = static_cast<char>(ch);
        }
    }
    if (!invalid) {
        for (uint32_t i = 0; i < static_cast<uint32_t>(Command::Invalid); ++i) {
            if (strcmp(line, kCommands[i]) == 0) {
                return static_cast<Command>(i);
            }
        }
    }
    return Command::Invalid;
}

bool Reply(const char* session, Command command, const char* reason = nullptr) noexcept {
    printf("RF_REPLY {\"session\":\"%s\",\"command\":\"%s\",\"ok\":%s", session,
           kCommands[static_cast<uint32_t>(command)], reason ? "false" : "true");
    if (reason) {
        printf(",\"reason\":\"%s\"", reason);
    }
    printf("}\n");
    return fflush(stdout) == 0 && !ferror(stdout);
}

// Grant, denial and elapsed-time signals are paired test keys in the same game frame.
// The actual pointer edges always traverse the window procedure.
bool Signal(nova::RuntimeToken runtime, Command command, rfobs::Event& event) noexcept {
    nova::InputState state{};
    if (nova::QueryInput(runtime, state) != Status::Ok || !state.focused || state.suspended || state.pressed) {
        return false;
    }
    const uint32_t code = static_cast<uint32_t>(command) - static_cast<uint32_t>(Command::Grant);
    event.edge = {state.generation, nova::InputKind::Press, code, true};
    nova::InputEdge release{state.generation, nova::InputKind::Release, code, true};
    uint64_t serial = 0;
    return code <= 2 && nova::QueueInput(runtime, event.edge, event.serial) == Status::Ok &&
           nova::QueueInput(runtime, release, serial) == Status::Ok && serial == event.serial + 1;
}

struct Run {
    rfobs::HiddenWindow& window;
    app::Application& owner;
    const char* session;
    const wchar_t* directory;
    uint64_t frames = 0;
    bool closeRequested = false;

    Status Execute(Command command) noexcept {
        if (command == Command::Invalid || (command == Command::Open) != (frames == 0)) {
            return Status::Invalid;
        }
        if (!window.Pump()) {
            return Status::Failed;
        }
        if (command == Command::Recapture) {
            return rfobs::Recapture(owner, session, directory);
        }
        rfobs::Event input{};
        if (command == Command::Open) {
            // Runtime input focus is explicit. Do not activate the HWND.
            if (nova::SetFocus(owner.runtime, true) != Status::Ok) {
                return Status::Failed;
            }
        } else if (command == Command::Down || command == Command::Up) {
            const UINT message = command == Command::Down ? WM_LBUTTONDOWN : WM_LBUTTONUP;
            if (!window.Send(owner.runtime, message, 720, 270, input)) {
                return Status::Failed;
            }
        } else if (!Signal(owner.runtime, command, input)) {
            return Status::Failed;
        }
        const ULONGLONG start = GetTickCount64();
        uint32_t version = 0;
        do {
            const Status result = rfobs::Tick(owner, (frames + 1) * 16666667, input, session, directory, version);
            if (result != Status::Pending) {
                if (result != Status::Ok || version != 0) {
                    return Status::Failed;
                }
                ++frames;
                return Status::Ok;
            }
            Sleep(1);
        } while (GetTickCount64() - start < 30000 && window.Pump());
        return Status::Failed;
    }

    bool Serve() noexcept {
        for (;;) {
            const Command command = ReadCommand();
            if (command == Command::End || command == Command::Close) {
                closeRequested = command == Command::Close;
                return !ferror(stdin);
            }
            const Status status = Execute(command);
            if (status == Status::Invalid || status == Status::Unavailable || status == Status::Stale) {
                if (!Reply(session, command, status == Status::Invalid ? "command" : "unavailable")) {
                    return false;
                }
                continue;
            }
            if (status != Status::Ok || !window.Isolated()) {
                fprintf(stderr, "execution failed: frame=%llu status=%u\n", frames, static_cast<unsigned>(status));
                (void)Reply(session, command, "execution");
                return false;
            }
            if (!Reply(session, command)) {
                return false;
            }
        }
    }
};

bool Drain(app::Application& owner, rfobs::HiddenWindow& window) noexcept {
    const ULONGLONG start = GetTickCount64();
    bool isolated = true;
    do {
        const Status status = app::Stop(owner);
        if (status != Status::Pending) {
            return status == Status::Ok && !owner.state && !owner.display && !owner.sourceReferences &&
                   owner.runtime == nova::RuntimeToken{} && isolated && window.Isolated();
        }
        isolated = window.Pump() && isolated;
        Sleep(1);
    } while (GetTickCount64() - start < 30000);
    return false;
}
} // namespace

int main(int argc, char** argv) {
    wchar_t directory[32768]{};
    const DWORD size = GetCurrentDirectoryW(32768, directory);
    if (argc != 2 || !size || size >= 32768 || !ValidSession(argv[1]) || !SelectPackage()) {
        return 2;
    }
    app::Config config{};
    const nova::coreclr::Result loaded = nova::coreclr::LoadGame(config.game);
    if (loaded.status != NOVA_LANG_OK) {
        fprintf(stderr, "managed status=%u stage=%u detail=%d\n", loaded.status, static_cast<unsigned>(loaded.stage),
                loaded.detail);
        return 3;
    }
    rfobs::HiddenWindow window;
    if (!window.Open(kWidth, kHeight)) {
        fprintf(stderr, "window error=%lu\n", GetLastError());
        return 4;
    }
    config.surface = {window.Handle(), nullptr, kWidth, kHeight, 1, 1};
    config.target = nova::resources::Target::Windows;
    config.profile = nova::resources::Profile::Development;
    config.abi = app::kAbi;
    config.packages[0] = app::kPackages[0];
    config.packages[1] = app::kPackages[1];
    app::Application owner{};
    Run run{window, owner, argv[1], directory};
    const Status opened = app::Open(owner, config);
    const bool served = opened == Status::Ok && run.Serve();
    const bool released = Drain(owner, window);
    const bool closed = released && window.Close();
    const bool ok = served && closed;
    if (run.closeRequested && !Reply(run.session, Command::Close, ok ? nullptr : "cleanup")) {
        return 6;
    }
    return ok ? 0 : 5;
}
