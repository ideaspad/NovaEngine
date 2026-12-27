#include "case.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <string.h>

namespace {
constexpr wchar_t kClass[] = L"Nova V07 Surface";

struct Extent {
    int width;
    int height;
};
constexpr Extent kClients[]{{64, 32}, {96, 64}, {64, 32}};

// One case per process. Only the thread that created the window touches this state.
struct Window {
    HWND handle = nullptr;
    unsigned step = 0;
    unsigned serial = 0;
    Extent reported{};
    bool interrupted = false;
};
Window host{};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM key, LPARAM data) noexcept {
    if (message == WM_CLOSE) {
        // Start borrows the window until the final Tick has drained the display.
        host.interrupted = true;
        return 0;
    }
    if (message == WM_SIZE && window == host.handle && key == SIZE_RESTORED) {
        host.reported = {LOWORD(data), HIWORD(data)};
        ++host.serial;
    }
    return DefWindowProcW(window, message, key, data);
}

bool Matches(HWND window, Extent expected) noexcept {
    RECT client{};
    DWORD process = 0;
    return window && window == host.handle && IsWindow(window) && !IsWindowVisible(window) && !IsIconic(window) &&
           GetWindowThreadProcessId(window, &process) == GetCurrentThreadId() && process == GetCurrentProcessId() &&
           GetClientRect(window, &client) && !client.left && !client.top && client.right == expected.width &&
           client.bottom == expected.height;
}

int Run(int argc, char** argv) noexcept {
    const nova::graphics::Surface surface{host.handle, nullptr, 64, 32, 1, 1};
    if (!Matches(host.handle, kClients[0]) || !surface_case::Start(surface, argc, argv)) {
        return 1;
    }
    for (;;) {
        MSG message{};
        for (unsigned i = 0; i < 256 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
            if (message.message == WM_QUIT) {
                host.interrupted = true;
                break;
            }
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        if (!surface_case::Tick()) {
            break;
        }
        if (MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
            host.interrupted = true;
            Sleep(1);
        }
    }
    const int result = surface_case::Exit();
    if (result != 0) {
        return result;
    }
    return !host.interrupted && host.step == 2 && Matches(host.handle, kClients[2]) ? 0 : 1;
}
} // namespace

namespace surface_case {
bool SetClient(const nova::graphics::Surface& current, uint32_t width, uint32_t height) noexcept {
    const HWND window = static_cast<HWND>(current.window);
    if (host.step >= 2 || host.interrupted || current.canvas || current.target != 1 || !current.generation ||
        current.width != static_cast<uint32_t>(kClients[host.step].width) ||
        current.height != static_cast<uint32_t>(kClients[host.step].height) || !Matches(window, kClients[host.step])) {
        return false;
    }
    const Extent next = kClients[host.step + 1];
    if (width != static_cast<uint32_t>(next.width) || height != static_cast<uint32_t>(next.height)) {
        return false;
    }
    const unsigned before = host.serial;
    // The borderless popup's window and client extents coincide in physical pixels.
    if (!SetWindowPos(window, nullptr, 0, 0, next.width, next.height,
                      SWP_NOACTIVATE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOOWNERZORDER) ||
        host.serial == before || host.reported.width != next.width || host.reported.height != next.height ||
        !Matches(window, next)) {
        fprintf(stderr, "surface size failed step=%u serial=%u reported=%dx%d\n", host.step, host.serial,
                host.reported.width, host.reported.height);
        return false;
    }
    ++host.step;
    return true;
}
} // namespace surface_case

int main(int argc, char** argv) {
    if (argc != 15 || strcmp(argv[1], "--trace") != 0) {
        return 2;
    }
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        return 1;
    }
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = WindowProc;
    wc.lpszClassName = kClass;
    if (!wc.hInstance || !RegisterClassW(&wc)) {
        return 1;
    }
    int result = 1;
    host.handle = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"Nova", WS_POPUP, 0, 0, kClients[0].width,
                                  kClients[0].height, nullptr, nullptr, wc.hInstance, nullptr);
    if (host.handle) {
        result = Run(argc, argv);
        if (!DestroyWindow(host.handle)) {
            result = 1;
        }
        host.handle = nullptr;
    }
    if (!UnregisterClassW(kClass, wc.hInstance)) {
        return 1;
    }
    return result;
}
