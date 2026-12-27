#include "app.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <stdio.h>
#include <string.h>

#if defined(NOVA_GRAPHICS_TRACE)
#include <io.h>
#endif

namespace {
constexpr wchar_t kClass[] = L"Nova V07";
using sample_app::kHeight;
using sample_app::kWidth;

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM key, LPARAM data) noexcept {
    if (message == WM_CLOSE) {
        // The surface borrows the HWND through the final cleanup tick.
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, key, data);
}

bool PumpMessages() noexcept {
    MSG message{};
    for (unsigned i = 0; i < 256 && PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE); ++i) {
        if (message.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return true;
}

#if defined(NOVA_GRAPHICS_TRACE)
// Inherited anonymous pipes are synchronous. Each direction has one slot.
// Only the window thread calls the application. A slow reader cannot stop
// the input worker from observing EOF or the window from draining the device.
struct Worker {
    HANDLE wake = nullptr;
    HANDLE done = nullptr;
    HANDLE thread = nullptr;

    bool Start(LPTHREAD_START_ROUTINE entry, void* context) noexcept {
        wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        done = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (wake && done) {
            thread = CreateThread(nullptr, 0, entry, context, 0, nullptr);
        }
        return thread != nullptr;
    }

    bool Wait(HANDLE stop) const noexcept {
        HANDLE events[] = {stop, wake};
        return WaitForMultipleObjects(2, events, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
    }

    bool Finished() const noexcept {
        return !thread || WaitForSingleObject(thread, 0) == WAIT_OBJECT_0;
    }

    void Close() noexcept {
        if (thread) {
            // Stop may race the worker between testing the event and entering
            // synchronous I/O. Retry cancellation until the thread has left.
            while (!Finished()) {
                CancelSynchronousIo(thread);
                MsgWaitForMultipleObjectsEx(1, &thread, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                PumpMessages();
            }
            CloseHandle(thread);
        }
        if (done) {
            CloseHandle(done);
        }
        if (wake) {
            CloseHandle(wake);
        }
    }
};

struct Pipes {
    HANDLE input = nullptr;
    HANDLE output = nullptr;
    HANDLE stop = nullptr;
    Worker reader{};
    Worker writer{};
    char request[nova::trace::kCommandBytes + 1]{};
    uint32_t requestBytes = 0;
    char reply[nova::trace::kReplyBytes + 1]{};
    DWORD replyBytes = 0;
    bool sending = false;

    static DWORD WINAPI Read(void* data) noexcept {
        Pipes& pipes = *static_cast<Pipes*>(data);
        char block[2048]{};
        unsigned used = 0;
        bool invalid = false;
        while (WaitForSingleObject(pipes.stop, 0) == WAIT_TIMEOUT) {
            DWORD count = 0;
            if (!ReadFile(pipes.input, block, sizeof(block), &count, nullptr)) {
                const DWORD error = GetLastError();
                return error == ERROR_BROKEN_PIPE || error == ERROR_HANDLE_EOF ? 0 : 1;
            }
            if (!count) {
                return 0;
            }
            for (DWORD i = 0; i < count; ++i) {
                const char c = block[i];
                if (c != '\n') {
                    if (c < ' ' || c > '~' || used == sizeof(pipes.request) - 1) {
                        invalid = true;
                    } else {
                        pipes.request[used++] = c;
                    }
                    continue;
                }
                // Drain malformed lines through LF. Never run a valid prefix.
                pipes.requestBytes = invalid ? 0 : used;
                pipes.request[pipes.requestBytes] = '\0';
                if (!SetEvent(pipes.reader.done) || !pipes.reader.Wait(pipes.stop)) {
                    return 1;
                }
                used = 0;
                invalid = false;
            }
        }
        return 0;
    }

    static DWORD WINAPI Write(void* data) noexcept {
        Pipes& pipes = *static_cast<Pipes*>(data);
        while (pipes.writer.Wait(pipes.stop)) {
            DWORD sent = 0;
            if (!WriteFile(pipes.output, pipes.reply, pipes.replyBytes, &sent, nullptr) || sent != pipes.replyBytes ||
                !SetEvent(pipes.writer.done)) {
                return 1;
            }
        }
        return 0;
    }

    bool Open() noexcept {
        input = GetStdHandle(STD_INPUT_HANDLE);
        const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(out) != FILE_TYPE_PIPE) {
            return false;
        }
        // Keep stdout byte-exact for the wire. The debug device's final printf
        // and any other application diagnostics belong on the separate log.
        const HANDLE self = GetCurrentProcess();
        if (!DuplicateHandle(self, out, self, &output, 0, FALSE, DUPLICATE_SAME_ACCESS) || _fileno(stderr) < 0 ||
            _fileno(stdout) < 0 || _dup2(_fileno(stderr), _fileno(stdout)) != 0) {
            return false;
        }
        stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        return stop && reader.Start(Read, this) && writer.Start(Write, this);
    }

    bool Pending() noexcept {
        if (sending && WaitForSingleObject(writer.done, 0) == WAIT_OBJECT_0) {
            sending = false;
        }
        return sending;
    }

    void Poll(sample_app::App& app) noexcept {
        if (writer.Finished()) {
            app.Finish(true);
            return;
        }
        if (reader.Finished()) {
            DWORD code = 0;
            app.Finish(!GetExitCodeThread(reader.thread, &code) || code != 0);
            return;
        }
        if (Pending() || !app.Accepting() || WaitForSingleObject(reader.done, 0) != WAIT_OBJECT_0) {
            return;
        }
        uint32_t used = 0;
        if (!app.Exchange(request, requestBytes, reply, sizeof(reply), used) || !used || used >= sizeof(reply)) {
            app.Finish(true);
            return;
        }
        reply[used] = '\n';
        replyBytes = used + 1;
        sending = true;
        if (!SetEvent(writer.wake) || !SetEvent(reader.wake)) {
            app.Finish(true);
        }
    }

    bool Drain() noexcept {
        // EOF can be a half close. Give the last reply time to reach a reader
        // without trapping shutdown if the other process never drains stdout.
        const ULONGLONG start = GetTickCount64();
        while (Pending()) {
            if (writer.Finished() || GetTickCount64() - start >= 2000) {
                return false;
            }
            PumpMessages();
            MsgWaitForMultipleObjectsEx(1, &writer.thread, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        }
        return true;
    }

    void Close() noexcept {
        if (stop) {
            SetEvent(stop);
            reader.Close();
            writer.Close();
            CloseHandle(stop);
        }
        if (output) {
            CloseHandle(output);
        }
    }
};
#endif

bool ValidMode(const char* mode) noexcept {
#if defined(NOVA_GRAPHICS_TRACE)
#if defined(NOVA_TRACE_UPDATES) && NOVA_TRACE_UPDATES
    if (strcmp(mode, "--update") == 0 || strcmp(mode, "--update-read") == 0) {
        return true;
    }
#endif
#if defined(NOVA_GRAPHICS_TESTS)
    if (strcmp(mode, "--trace-loss") == 0) {
        return true;
    }
#endif
    return strcmp(mode, "--trace") == 0 || strcmp(mode, "--trace-read") == 0;
#else
    return strcmp(mode, "--play") == 0;
#endif
}

int Run(HWND window, int argc, char** argv) noexcept {
    RECT client{};
    if (!GetClientRect(window, &client) || client.right != static_cast<LONG>(kWidth) ||
        client.bottom != static_cast<LONG>(kHeight) || IsWindowVisible(window)) {
        return 1;
    }
#if defined(NOVA_GRAPHICS_TRACE)
    Pipes pipes{};
    if (!pipes.Open()) {
        pipes.Close();
        return 2;
    }
#endif
    int result = 1;
    sample_app::App app{};
    const nova::graphics::Surface surface{window, nullptr, kWidth, kHeight, 1, 1};
    if (app.Start(surface, argc, argv)) {
        for (;;) {
            if (!PumpMessages()) {
                app.Finish();
            }
            if (!app.Tick()) {
                break;
            }
#if defined(NOVA_GRAPHICS_TRACE)
            if (!app.quitting) {
                pipes.Poll(app);
            }
#endif
            if (MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_ALLINPUT, MWMO_INPUTAVAILABLE) == WAIT_FAILED) {
                app.Finish(true);
            }
        }
        result = app.Exit();
    }
#if defined(NOVA_GRAPHICS_TRACE)
    if (!pipes.Drain()) {
        result = 1;
    }
    pipes.Close();
#endif
    return result;
}
} // namespace

#if defined(NOVA_GRAPHICS_TESTS)
namespace sample_app {
Status LoseDevice(App& app) noexcept {
    const HWND window = static_cast<HWND>(app.config.surface.window);
    if (!app.config.display || !IsWindow(window) || IsWindowVisible(window)) {
        return Status::Conflict;
    }
    return g::test::RemoveLocal(*app.config.display);
}

Status RestoreSurface(App&) noexcept {
    return Status::Ok;
}
} // namespace sample_app
#endif

int main(int argc, char** argv) {
    if (argc < 2 || !ValidMode(argv[1])) {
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
    const HWND window = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"Nova", WS_POPUP, 0, 0, kWidth, kHeight, nullptr,
                                        nullptr, wc.hInstance, nullptr);
    int result = 1;
    if (window) {
        result = Run(window, argc, argv);
        if (!DestroyWindow(window)) {
            result = 1;
        }
    }
    if (!UnregisterClassW(kClass, wc.hInstance)) {
        result = 1;
    }
    return result;
}
