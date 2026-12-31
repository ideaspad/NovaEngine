#include <nova/ui_win32_ime.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <imm.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

namespace nova::ui::layout {
namespace {
static_assert(sizeof(wchar_t) == 2 && kMaxTextBytes <= INT_MAX / sizeof(wchar_t));

[[nodiscard]] bool OwnsWindow(HWND window) noexcept {
    return window && GetWindowThreadProcessId(window, nullptr) == GetCurrentThreadId();
}

class InputContext {
public:
    explicit InputContext(HWND window) noexcept : m_window(window), m_context(ImmGetContext(window)) {}
    ~InputContext() {
        if (m_context) {
            ImmReleaseContext(m_window, m_context);
        }
    }
    InputContext(const InputContext&) = delete;
    InputContext& operator=(const InputContext&) = delete;

    [[nodiscard]] HIMC Get() const noexcept {
        return m_context;
    }

private:
    HWND m_window;
    HIMC m_context;
};

[[nodiscard]] Status ReadText(HIMC context, Win32Ime& ime, uint64_t token, ImeText kind) noexcept {
    const DWORD source = kind == ImeText::Result ? GCS_RESULTSTR : GCS_COMPSTR;
    const LONG bytes = ImmGetCompositionStringW(context, source, nullptr, 0);
    if (bytes < 0) {
        return Status::Unavailable;
    }
    if (bytes % 2 != 0) {
        return Status::InvalidArgument;
    }
    const uint32_t units = static_cast<uint32_t>(bytes / 2);
    if (!units) {
        return ime.Text(token, kind, nullptr, 0);
    }
    if (units > kMaxTextBytes) {
        return Status::Capacity;
    }
    wchar_t* text = static_cast<wchar_t*>(malloc(static_cast<size_t>(bytes)));
    if (!text) {
        return Status::Capacity;
    }
    const LONG read = ImmGetCompositionStringW(context, source, text, static_cast<DWORD>(bytes));
    const Status result = read == bytes ? ime.Text(token, kind, text, units) : Status::Unavailable;
    free(text);
    return result;
}
} // namespace

Status PositionWin32Ime(void* window, const KeyboardState& keyboard) noexcept {
    const HWND hwnd = static_cast<HWND>(window);
    if (!OwnsWindow(hwnd)) {
        return Status::InvalidArgument;
    }
    if (!keyboard.requested || !keyboard.token || keyboard.row == kNone) {
        return Status::Unavailable;
    }
    const Rect& area = keyboard.area;
    if (!(area.x >= 0 && area.y >= 0 && area.width > 0 && area.height > 0 && area.x + area.width <= kMaxExtent &&
          area.y + area.height <= kMaxExtent)) {
        return Status::InvalidArgument;
    }
    RECT client{};
    if (!GetClientRect(hwnd, &client)) {
        return Status::Unavailable;
    }
    // Exclude the whole visible editor, including partially covered pixels.
    const LONG left = static_cast<LONG>(area.x);
    const LONG top = static_cast<LONG>(area.y);
    const LONG right = static_cast<LONG>(ceil(static_cast<double>(area.x) + area.width));
    const LONG bottom = static_cast<LONG>(ceil(static_cast<double>(area.y) + area.height));
    if (left >= client.right || top >= client.bottom) {
        return Status::Unavailable;
    }
    const RECT visible{left, top, right < client.right ? right : client.right,
                       bottom < client.bottom ? bottom : client.bottom};
    const InputContext input(hwnd);
    if (!input.Get()) {
        return Status::Unavailable;
    }
    COMPOSITIONFORM composition{CFS_POINT, {left, top}, {}};
    CANDIDATEFORM candidate{0, CFS_EXCLUDE, {left, visible.bottom}, visible};
    if (!ImmSetCompositionWindow(input.Get(), &composition) || !ImmSetCandidateWindow(input.Get(), &candidate)) {
        return Status::Unavailable;
    }
    return Status::Ok;
}

Win32Ime::Win32Ime(Controls& controls, void* window) noexcept : m_controls(controls), m_window(window) {}

Status Win32Ime::Text(uint64_t token, ImeText kind, const wchar_t* data, uint32_t units) noexcept {
    if (!OwnsWindow(static_cast<HWND>(m_window))) {
        return Status::InvalidArgument;
    }
    if (!token || token != m_token || token != m_controls.Keyboard().token) {
        return Status::Stale;
    }
    if (kind != ImeText::Preedit && kind != ImeText::Result) {
        return Status::InvalidArgument;
    }
    if (units > kMaxTextBytes) {
        return Status::Capacity;
    }
    if (units == 0 && kind == ImeText::Preedit) {
        const Status canceled = m_controls.Cancel(token);
        if (canceled == Status::Ok) {
            m_token = 0;
        }
        return canceled;
    }
    if (!data || !units) {
        return Status::InvalidArgument;
    }
    const int length = static_cast<int>(units);
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, length, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return Status::InvalidArgument;
    }
    if (static_cast<uint32_t>(bytes) > kMaxTextBytes) {
        return Status::Capacity;
    }
    char* utf8 = static_cast<char*>(malloc(static_cast<size_t>(bytes)));
    if (!utf8) {
        return Status::Capacity;
    }
    const int written = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, data, length, utf8, bytes, nullptr, nullptr);
    Status status = Status::InvalidArgument;
    if (written == bytes && !memchr(utf8, 0, static_cast<size_t>(bytes))) {
        const Utf8 value{utf8, static_cast<uint32_t>(bytes)};
        status = kind == ImeText::Result ? m_controls.Commit(token, value) : m_controls.Composition(token, value);
    }
    free(utf8);
    if (status == Status::Ok && kind == ImeText::Result) {
        // Do not rebind late results to the post-commit token. Only use it
        // to consume the current composition's WM_CHAR echo until its end.
        m_token = 0;
        m_echo = m_controls.Keyboard().token;
    }
    return status;
}

Status Win32Ime::Read(uint32_t flags) noexcept {
    if (!m_token || m_token != m_controls.Keyboard().token) {
        return Status::Stale;
    }
    if (!flags) {
        return Text(m_token, ImeText::Preedit, nullptr, 0);
    }
    const InputContext input(static_cast<HWND>(m_window));
    if (!input.Get()) {
        return Status::Unavailable;
    }
    if (flags & GCS_RESULTSTR) {
        const Status status = ReadText(input.Get(), *this, m_token, ImeText::Result);
        if (status != Status::Ok || !(flags & GCS_COMPSTR)) {
            return status;
        }
        // A single IMM message may carry both a finished result and a new
        // preedit. Only this message may advance the session without START.
        const LONG bytes = ImmGetCompositionStringW(input.Get(), GCS_COMPSTR, nullptr, 0);
        if (bytes <= 0) {
            return bytes == 0 ? Status::Ok : Status::Unavailable;
        }
        m_token = m_echo;
        m_echo = 0;
    }
    if (flags & GCS_COMPSTR) {
        return ReadText(input.Get(), *this, m_token, ImeText::Preedit);
    }
    return Status::Ok;
}

ImeReply Win32Ime::Message(uint32_t message, uintptr_t wParam, intptr_t lParam) noexcept {
    if (!OwnsWindow(static_cast<HWND>(m_window))) {
        return {Status::InvalidArgument, false};
    }
    switch (message) {
        case WM_IME_STARTCOMPOSITION: {
            const KeyboardState state = m_controls.Keyboard();
            m_echo = 0;
            m_token = state.requested ? state.token : 0;
            return {m_token ? Status::Ok : Status::Unavailable, m_token != 0};
        }
        case WM_IME_COMPOSITION:
            return {Read(static_cast<uint32_t>(lParam)), true};
        case WM_IME_ENDCOMPOSITION: {
            const Status status = m_token ? m_controls.Cancel(m_token) : Status::Ok;
            m_token = 0;
            m_echo = 0;
            return {status, true};
        }
        case WM_CHAR:
        case WM_IME_CHAR: {
            const uint64_t current = m_controls.Keyboard().token;
            return {Status::Ok, current && (current == m_token || current == m_echo)};
        }
        case WM_KEYDOWN:
            if (wParam == VK_ESCAPE && m_token && m_token == m_controls.Keyboard().token) {
                return {Text(m_token, ImeText::Preedit, nullptr, 0), true};
            }
            break;
        case WM_KILLFOCUS:
            m_token = 0;
            m_echo = 0;
            m_controls.Blur();
            break;
    }
    return {};
}
} // namespace nova::ui::layout
