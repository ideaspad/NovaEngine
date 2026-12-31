#include "capture.hpp"
#include "coreclr_launcher.hpp"
#include "hidden_window.hpp"
#include "packages.hpp"

#include <stdio.h>
#include <string.h>
#include <wchar.h>

namespace {
using nova::Status;
namespace app = nova::app;
constexpr int kWidth = 960;
constexpr int kHeight = 540;

bool ValidSession(const char* text) noexcept {
    if (strlen(text) != 36) {
        return false;
    }
    for (uint32_t i = 0; i < 36; ++i) {
        const bool separator = i == 8 || i == 13 || i == 18 || i == 23;
        if (separator ? text[i] != '-' : !strchr("0123456789abcdef", text[i])) {
            return false;
        }
    }
    return true;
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

struct Run {
    rfobs::HiddenWindow& window;
    app::Application& owner;
    const char* session;
    const wchar_t* directory;
    uint64_t frames = 0;
    uint32_t version = 0;

    bool Step(UINT message = 0, int x = 0, int y = 0) noexcept {
        rfobs::Event event{};
        if (!window.Pump() || (message && !window.Send(owner.runtime, message, x, y, event))) {
            fprintf(stderr, "input message=%u x=%d y=%d error=%lu\n", message, x, y, GetLastError());
            return false;
        }
        const ULONGLONG start = GetTickCount64();
        do {
            // Scripted clock. Polls before dispatch never resend an input.
            const Status result = rfobs::Tick(owner, (frames + 1) * 16666667, event, session, directory, version);
            if (result != Status::Pending) {
                if (result != Status::Ok || !window.Isolated()) {
                    return false;
                }
                ++frames;
                return true;
            }
            Sleep(1);
        } while (GetTickCount64() - start < 30000 && window.Pump());
        return false;
    }

    bool Tap(int x, int y) noexcept {
        return Step(WM_LBUTTONDOWN, x, y) && Step(WM_LBUTTONUP, x, y);
    }

    bool Space() noexcept {
        return Step(WM_KEYDOWN) && Step(WM_KEYUP);
    }

    bool Switch(uint32_t requested) noexcept {
        if (version == requested || !Space()) {
            return false;
        }
        for (uint32_t i = 0; version != requested && i < 60; ++i) {
            if (!Step()) {
                return false;
            }
        }
        return version == requested;
    }

    bool Execute(const char* scenario) noexcept {
        // Only the Runtime changes focus. The HWND stays unfocused throughout.
        if (nova::SetFocus(owner.runtime, true) != Status::Ok || !Step() || version != 0) {
            return false;
        }
        if (strcmp(scenario, "plain") == 0) {
            return Tap(856, 262) && Tap(856, 262) && Tap(700, 433);
        }
        if (strcmp(scenario, "overlay") == 0) {
            return Space() && Tap(856, 262) && Space() && Tap(856, 262);
        }
        if (strcmp(scenario, "resize") == 0) {
            const nova::graphics::Surface next{
                window.Handle(), nullptr, 768, 432, owner.surface.target, owner.surface.generation + 1};
            return window.Resize(768, 432) && app::Resize(owner, next) == Status::Ok && Step() && Tap(685, 210);
        }
        return strcmp(scenario, "swap") == 0 && Switch(1) && Switch(0) && Tap(856, 262);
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
    if (argc != 3 || !size || size >= 32768 || !ValidSession(argv[1]) || !SelectPackage()) {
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
    RECT rectangle{};
    if (!GetWindowRect(window.Handle(), &rectangle)) {
        return 4;
    }
    printf("RF_WINDOW {\"session\":\"%s\",\"pid\":%lu,\"right\":%ld,\"desktopLeft\":%d,"
           "\"visible\":false,\"focused\":false,\"injected\":true,\"build\":\"%s\",\"languageBuild\":\"%s\"}\n",
           argv[1], GetCurrentProcessId(), rectangle.right, GetSystemMetrics(SM_XVIRTUALSCREEN), NOVA_LIBRARY_BUILD_ID,
           NOVA_LANG_BUILD_ID);
    fflush(stdout);
    config.surface = {window.Handle(), nullptr, kWidth, kHeight, 1, 1};
    config.target = nova::resources::Target::Windows;
    config.profile = nova::resources::Profile::Development;
    config.abi = app::kAbi;
    config.packages[0] = app::kPackages[0];
    config.packages[1] = app::kPackages[1];
    app::Application owner{};
    Run run{window, owner, argv[1], directory};
    const Status opened = app::Open(owner, config);
    nova::graphics::Stats initial{};
    const bool executed = opened == Status::Ok && owner.display &&
                          nova::graphics::Inspect(*owner.display, initial) == Status::Ok && run.Execute(argv[2]);
    const bool released = Drain(owner, window);
    const bool closed = released && window.Close();
    const bool ok = executed && closed;
    printf("RF_STOP {\"session\":\"%s\",\"ok\":%s,\"frames\":%llu,\"open\":%u,\"closed\":%s,"
           "\"vendor\":%u,\"adapter\":%u}\n",
           argv[1], ok ? "true" : "false", run.frames, static_cast<unsigned>(opened), closed ? "true" : "false",
           initial.adapterVendor, initial.adapterDevice);
    return ok && fflush(stdout) == 0 && !ferror(stdout) ? 0 : 5;
}
