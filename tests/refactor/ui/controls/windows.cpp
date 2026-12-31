#include <nova/ui_win32_ime.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <imm.h>
#include <stdio.h>
#include <string.h>

namespace {
using namespace nova::ui::layout;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            fprintf(stderr, "ui_windows at %d failed (%s)\n", __LINE__, #condition);                                   \
            return false;                                                                                              \
        }                                                                                                              \
    } while (false)

struct Dispatch {
    Win32Ime* adapter = nullptr;
    UINT expected = 0;
    uint32_t sent = 0;
    uint32_t observed = 0;
    ImeReply reply{};
};

LRESULT CALLBACK WindowProc(HWND window, UINT message, WPARAM w, LPARAM l) {
    Dispatch* state = reinterpret_cast<Dispatch*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (state && state->adapter && message == state->expected && message) {
        state->expected = 0;
        ++state->sent;
        state->reply = state->adapter->Message(message, w, l);
        return 0;
    }
    if (message >= WM_IME_STARTCOMPOSITION && message <= WM_IME_COMPOSITION) {
        if (state) {
            ++state->observed;
        }
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

// No focus, activation or keyboard-layout changes. A fresh, non-default
// input context is associated only with the test thread's hidden window.
class PrivateWindow {
public:
    PrivateWindow() = default;
    PrivateWindow(const PrivateWindow&) = delete;
    PrivateWindow& operator=(const PrivateWindow&) = delete;
    ~PrivateWindow() {
        Close();
    }

    bool Open() {
        WNDCLASSW type{};
        type.hInstance = GetModuleHandleW(nullptr);
        type.lpszClassName = L"NovaPrivateImeTest";
        type.lpfnWndProc = WindowProc;
        m_class = RegisterClassW(&type);
        CHECK(m_class);
        window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, type.lpszClassName, L"", WS_POPUP, -30000, -30000,
                                 640, 360, nullptr, nullptr, type.hInstance, nullptr);
        CHECK(window && Hidden());
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(&dispatch));
        context = ImmCreateContext();
        CHECK(context);
        m_old = ImmAssociateContext(window, context);
        const HIMC active = ImmGetContext(window);
        const bool isolated = active == context && m_old != context;
        if (active) {
            ImmReleaseContext(window, active);
        }
        CHECK(isolated);
        return true;
    }

    bool Hidden() const {
        return !IsWindowVisible(window) && GetFocus() != window && GetActiveWindow() != window &&
               GetKeyboardLayout(0) == m_layout;
    }

    bool Close() {
        bool ok = true;
        if (window) {
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            if (context) {
                ok = ImmAssociateContext(window, m_old) == context;
                ok = ImmDestroyContext(context) && ok;
                context = nullptr;
            }
            ok = DestroyWindow(window) && ok;
            window = nullptr;
        }
        if (m_class) {
            ok = UnregisterClassW(MAKEINTRESOURCEW(m_class), GetModuleHandleW(nullptr)) && ok;
            m_class = 0;
        }
        return ok && GetKeyboardLayout(0) == m_layout;
    }

    bool Send(UINT message, WPARAM w = 0, LPARAM l = 0, Status expected = Status::Ok, bool handled = true) {
        CHECK(Hidden());
        dispatch.expected = message;
        CHECK(SendMessageW(window, message, w, l) == 0);
        CHECK(!dispatch.expected && dispatch.reply.status == expected && dispatch.reply.handled == handled);
        return true;
    }

    Dispatch dispatch{};
    HWND window = nullptr;
    HIMC context = nullptr;

private:
    ATOM m_class = 0;
    HIMC m_old = nullptr;
    const HKL m_layout = GetKeyboardLayout(0);
};

struct Report {
    BOOL hasIme = FALSE;
    BOOL open = FALSE;
    BOOL set = FALSE;
    BOOL complete = FALSE;
    LONG preeditBytes = -1;
    LONG resultBytes = -1;
    LONG readBytes = -1;
    uint32_t sent = 0;
    uint32_t observed = 0;
    uint32_t preeditRuns = 0;
    bool resultApplied = false;
    wchar_t units[2]{};
    RECT placement[2]{};
    uint64_t token[2]{};
    bool hidden = false;
    bool stopped = false;
    char finalText[2][12]{};
};

bool Equals(Utf8 text, const char* expected) {
    return text.size == strlen(expected) && (!text.size || (text.data && !memcmp(text.data, expected, text.size)));
}

bool Match(const Controls& controls, uint32_t row, const char* text, const char* preedit) {
    const EditView view = controls.Edit(row);
    return Equals(view.text, text) && Equals(view.preedit, preedit);
}

bool CheckPlacement(const PrivateWindow& host, const Controls& controls, Report& report, uint32_t row, LONG x, LONG y) {
    const KeyboardState keyboard = controls.Keyboard();
    CHECK(keyboard.requested && keyboard.token && keyboard.row == row);
    CHECK(PositionWin32Ime(host.window, keyboard) == Status::Ok);
    COMPOSITIONFORM comp{};
    CANDIDATEFORM candidate{};
    CHECK(ImmGetCompositionWindow(host.context, &comp));
    CHECK(ImmGetCandidateWindow(host.context, 0, &candidate));
    CHECK(comp.dwStyle == CFS_POINT && comp.ptCurrentPos.x == x && comp.ptCurrentPos.y == y);
    CHECK(candidate.dwStyle == CFS_EXCLUDE && candidate.ptCurrentPos.x == x && candidate.ptCurrentPos.y == y + 40);
    CHECK(candidate.rcArea.left == x && candidate.rcArea.top == y && candidate.rcArea.right == x + 160 &&
          candidate.rcArea.bottom == y + 40);
    report.placement[row] = candidate.rcArea;
    report.token[row] = keyboard.token;
    return true;
}

// Only IMM32 supplies this payload. The notifications are explicitly sent
// to the test HWND and are never counted as physical keyboard input.
bool SystemResult(PrivateWindow& host, Controls& controls, Report& report) {
    report.hasIme = ImmIsIME(GetKeyboardLayout(0));
    report.open = ImmGetOpenStatus(host.context);
    CHECK(ImmGetCompositionStringW(host.context, GCS_RESULTSTR, nullptr, 0) <= 0);
    CHECK(host.Send(WM_IME_STARTCOMPOSITION));
    const uint64_t token = controls.Keyboard().token;
    wchar_t source[] = L"你好";
    constexpr DWORD kBytes = sizeof(source) - sizeof(wchar_t);
    report.set = ImmSetCompositionStringW(host.context, SCS_SETSTR, source, kBytes, nullptr, 0);
    report.preeditBytes = ImmGetCompositionStringW(host.context, GCS_COMPSTR, nullptr, 0);
    if (report.preeditBytes > 0) {
        CHECK(host.Send(WM_IME_COMPOSITION, 0, GCS_COMPSTR));
        CHECK(controls.Edit(0).preedit.size > 0 && !controls.Edit(0).text.size);
        ++report.preeditRuns;
    }
    report.complete = ImmNotifyIME(host.context, NI_COMPOSITIONSTR, CPS_COMPLETE, 0);
    report.resultBytes = ImmGetCompositionStringW(host.context, GCS_RESULTSTR, nullptr, 0);
    wchar_t actual[8]{};
    report.readBytes = ImmGetCompositionStringW(host.context, GCS_RESULTSTR, actual, sizeof(actual));
    CHECK(report.set && report.complete && report.resultBytes == static_cast<LONG>(kBytes) &&
          report.readBytes == report.resultBytes && !memcmp(actual, source, kBytes));
    memcpy(report.units, actual, kBytes);
    CHECK(host.Send(WM_IME_COMPOSITION, 0, GCS_RESULTSTR));
    CHECK(controls.Keyboard().token != token && Match(controls, 0, "你好", ""));
    CHECK(host.Send(WM_IME_COMPOSITION, 0, GCS_RESULTSTR, Status::Stale));
    CHECK(host.Send(WM_IME_CHAR, L'你'));
    CHECK(host.Send(WM_CHAR, L'好'));
    CHECK(host.Send(WM_IME_ENDCOMPOSITION));
    CHECK(host.Send(WM_CHAR, L'A', 0, Status::Ok, false));
    CHECK(Match(controls, 0, "你好", ""));
    report.resultApplied = true;
    return true;
}

bool Replay(PrivateWindow& host, Controls& controls, Win32Ime& ime, Report& report) {
    CHECK(host.Send(WM_IME_STARTCOMPOSITION));
    const uint64_t original = controls.Keyboard().token;
    CHECK(ime.Text(original, ImeText::Preedit, L"拼音", 2) == Status::Ok);
    CHECK(Match(controls, 0, "你好", "拼音"));
    CHECK(controls.Focus(1) == Status::Ok);
    CHECK(CheckPlacement(host, controls, report, 1, 240, 96));
    CHECK(controls.Keyboard().token != original);
    CHECK(ime.Text(original, ImeText::Result, L"旧", 1) == Status::Stale);
    CHECK(host.Send(WM_IME_COMPOSITION, 0, GCS_RESULTSTR, Status::Stale));
    CHECK(host.Send(WM_IME_ENDCOMPOSITION, 0, 0, Status::Stale));
    CHECK(Match(controls, 0, "你好", "") && Match(controls, 1, "", ""));

    CHECK(host.Send(WM_IME_STARTCOMPOSITION));
    const uint64_t active = controls.Keyboard().token;
    CHECK(ime.Text(active, ImeText::Preedit, L"中文", 2) == Status::Ok);
    CHECK(host.Send(WM_KEYDOWN, VK_ESCAPE));
    CHECK(controls.Keyboard().token != active && Match(controls, 1, "", ""));
    CHECK(ime.Text(active, ImeText::Result, L"晚", 1) == Status::Stale);
    CHECK(host.Send(WM_IME_ENDCOMPOSITION));

    CHECK(host.Send(WM_IME_STARTCOMPOSITION));
    const uint64_t retry = controls.Keyboard().token;
    CHECK(ime.Text(retry, ImeText::Preedit, L"输入", 2) == Status::Ok);
    const wchar_t broken[]{0xd800};
    CHECK(ime.Text(retry, ImeText::Result, broken, 1) == Status::InvalidArgument);
    CHECK(ime.Text(retry, ImeText::Result, L"A\0B", 3) == Status::InvalidArgument);
    wchar_t excessive[kMaxTextBytes / 3 + 1];
    for (wchar_t& unit : excessive) {
        unit = L'汉';
    }
    CHECK(ime.Text(retry, ImeText::Result, excessive, kMaxTextBytes / 3 + 1) == Status::Capacity);
    CHECK(controls.Keyboard().token == retry && Match(controls, 1, "", "输入"));
    CHECK(ime.Text(retry, ImeText::Result, L"中\U0001f680", 3) == Status::Ok);
    CHECK(Match(controls, 1, "中\U0001f680", ""));
    CHECK(ime.Text(retry, ImeText::Result, L"中\U0001f680", 3) == Status::Stale);
    CHECK(host.Send(WM_IME_ENDCOMPOSITION));
    CHECK(host.Send(WM_IME_STARTCOMPOSITION));
    const uint64_t lost = controls.Keyboard().token;
    CHECK(ime.Text(lost, ImeText::Preedit, L"焦", 1) == Status::Ok);
    CHECK(host.Send(WM_KILLFOCUS, 0, 0, Status::Ok, false));
    CHECK(!controls.Keyboard().requested && Match(controls, 1, "中\U0001f680", ""));
    CHECK(PositionWin32Ime(host.window, controls.Keyboard()) == Status::Unavailable);
    report.stopped = !controls.Keyboard().requested;
    CHECK(controls.Focus(1) == Status::Ok);
    CHECK(host.Send(WM_IME_STARTCOMPOSITION));
    CHECK(ime.Text(lost, ImeText::Result, L"晚", 1) == Status::Stale);
    CHECK(ime.Text(controls.Keyboard().token, ImeText::Result, L"好", 1) == Status::Ok);
    CHECK(host.Send(WM_IME_ENDCOMPOSITION));
    CHECK(Match(controls, 1, "中\U0001f680好", "") && Match(controls, 0, "你好", ""));
    return true;
}

bool Run(Report& report) {
    PrivateWindow host;
    CHECK(host.Open());
    Service service;
    Controls controls(service);
    Win32Ime ime(controls, host.window);
    host.dispatch.adapter = &ime;
    Node fields[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        Node& field = fields[i];
        field.source = {1, 1, 1, i + 1};
        field.kind = Kind::TextInput;
        field.input = Input::Receive;
        field.width = 160;
        field.height = 40;
        field.x = i ? 240.0f : 24.0f;
        field.y = i ? 96.0f : 32.0f;
    }
    Request request{fields, 2, 1, 1, 1};
    request.width = 640;
    request.height = 360;
    CHECK(controls.Prepare(request) == Status::Ok);
    CHECK(controls.Present({1, 1, 1, 1, 1, true}) == Status::Ok);
    CHECK(!controls.Keyboard().requested);
    CHECK(controls.Focus(0) == Status::Ok);
    CHECK(CheckPlacement(host, controls, report, 0, 24, 32));
    CHECK(SystemResult(host, controls, report));
    CHECK(Replay(host, controls, ime, report));
    for (uint32_t i = 0; i < 2; ++i) {
        const Utf8 text = controls.Edit(i).text;
        CHECK(text.size < sizeof(report.finalText[i]));
        memcpy(report.finalText[i], text.data, text.size);
    }
    report.sent = host.dispatch.sent;
    report.observed = host.dispatch.observed;
    report.hidden = host.Hidden();
    CHECK(report.hidden);
    host.dispatch.adapter = nullptr;
    CHECK(host.Close());
    return true;
}
} // namespace

int main() {
    Report report{};
    const bool passed = Run(report);
    const RECT& a = report.placement[0];
    const RECT& b = report.placement[1];
    printf("{\"passed\":%s,\"system\":{\"ime\":%d,\"open\":%d,\"set\":%d,\"complete\":%d,"
           "\"preeditBytes\":%ld,\"resultBytes\":%ld,\"readBytes\":%ld,\"preeditRuns\":%u,"
           "\"resultApplied\":%s,\"observedMessages\":%u,\"utf16\":[%u,%u]},\"injectedMessages\":%u,"
           "\"keyboard\":{\"tokens\":[%llu,%llu],\"placement\":[[%ld,%ld,%ld,%ld],[%ld,%ld,%ld,%ld]],"
           "\"stoppedOnBlur\":%s},\"hidden\":%s,\"finalText\":[\"%s\",\"%s\"],"
           "\"physicalKeyboard\":false,\"softKeyboardShown\":false}\n",
           passed ? "true" : "false", report.hasIme, report.open, report.set, report.complete, report.preeditBytes,
           report.resultBytes, report.readBytes, report.preeditRuns, report.resultApplied ? "true" : "false",
           report.observed, static_cast<unsigned>(report.units[0]), static_cast<unsigned>(report.units[1]), report.sent,
           report.token[0], report.token[1], a.left, a.top, a.right, a.bottom, b.left, b.top, b.right, b.bottom,
           report.stopped ? "true" : "false", report.hidden ? "true" : "false", report.finalText[0],
           report.finalText[1]);
    return passed ? 0 : 1;
}
