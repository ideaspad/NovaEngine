#include "suite.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>

namespace {
constexpr wchar_t kWindowClass[] = L"NovaGraphicsSuite";

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM key, LPARAM data) noexcept {
    if (message == WM_CLOSE) {
        // The swap chain borrows the HWND through the final shutdown tick.
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, key, data);
}

bool PumpMessages() noexcept {
    MSG message{};
    // Bound the work so a stream of input cannot starve completion polling.
    for (unsigned i = 0; i < 256 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
        if (message.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return true;
}

int Run(HWND window, int argc, char** argv) noexcept {
#if !defined(NOVA_GRAPHICS_TESTS)
    wchar_t show[2]{};
    if (GetEnvironmentVariableW(L"NOVA_GRAPHICS_SHOW", show, 2) == 1 && show[0] == L'1') {
        ShowWindow(window, SW_SHOWNOACTIVATE);
    }
#endif
    RECT client{};
    if (!GetClientRect(window, &client) || client.right - client.left != static_cast<LONG>(check::kWidth) ||
        client.bottom - client.top != static_cast<LONG>(check::kHeight)) {
        fprintf(stderr, "Unexpected Win32 graphics client size\n");
        return 1;
    }
    check::Suite suite{};
    const check::g::Surface surface{window, nullptr, check::kWidth, check::kHeight, 1, 1};
    if (!suite.Start(surface, argc, argv)) {
        return 1;
    }
    for (;;) {
        if (!PumpMessages()) {
            suite.failed = true;
            suite.done = true;
        }
        if (!suite.Tick()) {
            break;
        }
        // Hidden windows get no regular paint messages. Wake on input or the next poll.
        if (MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
            fprintf(stderr, "Win32 graphics wait failed (%lu)\n", GetLastError());
            suite.failed = true;
            suite.done = true;
        }
    }
    return suite.Exit();
}
} // namespace

#if defined(NOVA_GRAPHICS_TESTS)
namespace check {
Status LoseDevice(Suite& suite) noexcept {
    const auto window = static_cast<HWND>(suite.config.surface.window);
    if (!suite.config.display || !IsWindow(window) || IsWindowVisible(window)) {
        return Status::Conflict;
    }
    return g::test::RemoveLocal(suite.Screen());
}

Status RestoreSurface(Suite&) noexcept {
    // The D3D12 device is replaced on the same live window.
    return Status::Ok;
}
} // namespace check
#endif

int main(int argc, char** argv) {
    // Keep the client and swap-chain sizes in physical pixels at every display scale.
    if (!SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {
        fprintf(stderr, "Win32 graphics DPI initialization failed\n");
        return 1;
    }
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpfnWndProc = WindowProc;
    wc.lpszClassName = kWindowClass;
    if (!wc.hInstance || !RegisterClassW(&wc)) {
        fprintf(stderr, "Win32 graphics class registration failed (%lu)\n", GetLastError());
        return 1;
    }
    // A borderless top-level window keeps the client extent below caption minimums.
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kWindowClass, L"Nova Graphics", WS_POPUP, 0, 0, check::kWidth,
                                        check::kHeight, nullptr, nullptr, wc.hInstance, nullptr);
    int result = 1;
    if (window) {
        result = Run(window, argc, argv);
        if (!DestroyWindow(window)) {
            fprintf(stderr, "Win32 graphics window destruction failed (%lu)\n", GetLastError());
            result = 1;
        }
    } else {
        fprintf(stderr, "Win32 graphics window creation failed (%lu)\n", GetLastError());
    }
    if (!UnregisterClassW(kWindowClass, wc.hInstance)) {
        fprintf(stderr, "Win32 graphics class removal failed (%lu)\n", GetLastError());
        result = 1;
    }
    return result;
}
