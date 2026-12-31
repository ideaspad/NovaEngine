#include "window.hpp"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>

namespace counter {
namespace {

constexpr wchar_t kClass[] = L"NovaCounterClient";
#if !defined(NOVA_PACK_ONLY)
constexpr wchar_t kTitle[] = L"星辉商店 · Nova    F5 更新右卡    F6 重开并重置进度";
#else
constexpr wchar_t kTitle[] = L"星辉商店 · Nova";
#endif
constexpr int kWidth = 960;
constexpr int kHeight = 540;
constexpr DWORD kStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;

[[nodiscard]] bool IsGameKey(WPARAM key) noexcept {
#if !defined(NOVA_PACK_ONLY)
    if (key == VK_F6) {
        return true;
    }
#endif
    return key == VK_ESCAPE || key == VK_F5 || key == 'R' || (key >= '1' && key <= '3');
}

[[nodiscard]] bool IsMouse(UINT message) noexcept {
    return message == WM_MOUSEMOVE || message == WM_LBUTTONDOWN || message == WM_LBUTTONUP;
}

// Match the fixed presentation surface at the window's DPI, without changing
// the process or thread DPI policy, the active window or the stacking order.
[[nodiscard]] bool Fit(HWND hwnd) noexcept {
    RECT frame{0, 0, kWidth, kHeight};
    return AdjustWindowRectExForDpi(&frame, kStyle, FALSE, 0, GetDpiForWindow(hwnd)) &&
           SetWindowPos(hwnd, nullptr, 0, 0, frame.right - frame.left, frame.bottom - frame.top,
                        SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER);
}

} // namespace

struct Window::Native {
    static LRESULT CALLBACK Procedure(HWND hwnd, UINT message, WPARAM key, LPARAM data) noexcept {
        if (message == WM_NCCREATE) {
            const auto* info = reinterpret_cast<const CREATESTRUCTW*>(data);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(info->lpCreateParams));
        }
        auto* self = reinterpret_cast<Window*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(hwnd, message, key, data);
        }
        // Record only. A system message can reenter this code inside a display
        // call. The owner consumes the event after that call has returned.
        switch (message) {
            case WM_MOUSEACTIVATE:
                if (!self->m_visible) {
                    return MA_NOACTIVATEANDEAT;
                }
                break;
            case WM_ACTIVATE:
                self->m_failed |= !self->m_visible && LOWORD(key) != WA_INACTIVE;
                break;
            case WM_SHOWWINDOW:
            case WM_SETFOCUS:
                self->m_failed |= !self->m_visible && (message == WM_SETFOCUS || key != 0);
                break;
            case WM_DPICHANGED:
                if (self->m_visible && !Fit(hwnd)) {
                    self->m_failed = true;
                }
                return 0;
            case WM_PAINT:
                if (self->m_visible && !IsIconic(hwnd)) {
                    self->Push({message});
                }
                break;
            case WM_MOUSEMOVE:
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
                if (self->m_visible && !self->m_tracking) {
                    TRACKMOUSEEVENT leave{sizeof(leave), TME_LEAVE, hwnd, 0};
                    self->m_tracking = TrackMouseEvent(&leave) != FALSE;
                    self->m_failed |= !self->m_tracking;
                }
                self->Push({message, GET_X_LPARAM(data), GET_Y_LPARAM(data)});
                return 0;
            case WM_KEYDOWN:
                if (IsGameKey(key) && !(data & (1L << 30))) {
                    self->Push({message, 0, 0, static_cast<uint32_t>(key)});
                    return 0;
                }
                break;
            case WM_MOUSELEAVE:
                self->m_tracking = false;
                [[fallthrough]];
            case WM_KILLFOCUS:
            case WM_CAPTURECHANGED:
            case WM_CLOSE:
                self->Push({message});
                return 0;
            case WM_NCDESTROY:
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
                self->m_handle = nullptr;
                break;
        }
        return DefWindowProcW(hwnd, message, key, data);
    }
};

Window::~Window() {
    (void)Close();
}

bool Window::Open(bool visible) noexcept {
    if (m_module) {
        return false;
    }
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            kClass, &module)) {
        return false;
    }
    WNDCLASSW wc{};
    wc.hInstance = module;
    wc.lpszClassName = kClass;
    wc.lpfnWndProc = Native::Procedure;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    if (!wc.hCursor || !RegisterClassW(&wc)) {
        return false;
    }
    m_module = module;
    m_owner = GetCurrentThreadId();
    m_visible = visible;
    m_failed = false;
    m_tracking = false;
    m_expected = 0;
    m_head = 0;
    m_count = 0;
    m_serial = 0;
    const DWORD extended = visible ? 0 : WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW;
    const int x = visible ? CW_USEDEFAULT : GetSystemMetrics(SM_XVIRTUALSCREEN) - kWidth - 32;
    HWND hwnd = CreateWindowExW(extended, kClass, kTitle, visible ? kStyle : WS_POPUP, x, 0, kWidth, kHeight, nullptr,
                                nullptr, module, this);
    m_handle = hwnd;
    if (!hwnd ||
        (visible && (!Fit(hwnd) || !SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                                                 SWP_SHOWWINDOW | SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER |
                                                     SWP_NOMOVE | SWP_NOSIZE))) ||
        !Healthy()) {
        (void)Close();
        return false;
    }
    return true;
}

bool Window::Healthy() const noexcept {
    const auto hwnd = static_cast<HWND>(m_handle);
    DWORD process = 0;
    if (!hwnd || m_failed || m_owner != GetCurrentThreadId() || GetWindowThreadProcessId(hwnd, &process) != m_owner ||
        process != GetCurrentProcessId() ||
        GetWindowLongPtrW(hwnd, GWLP_USERDATA) != reinterpret_cast<LONG_PTR>(this)) {
        return false;
    }
    RECT client{};
    if (m_visible && IsIconic(hwnd)) {
        return true;
    }
    if (!GetClientRect(hwnd, &client) || client.right != kWidth || client.bottom != kHeight) {
        return false;
    }
    if (m_visible) {
        return IsWindowVisible(hwnd) != FALSE;
    }
    RECT outer{};
    return !IsWindowVisible(hwnd) && GetFocus() != hwnd && GetCapture() != hwnd && GetForegroundWindow() != hwnd &&
           GetWindowRect(hwnd, &outer) && outer.right < GetSystemMetrics(SM_XVIRTUALSCREEN);
}

void Window::Push(Input event) noexcept {
    // During a native move loop or a display call, many synchronous paints can
    // arrive before Next gets control. One request redraws the current view.
    if (m_visible && m_count && event.message == WM_PAINT &&
        m_pending[(m_head + m_count - 1) % kCapacity].message == WM_PAINT) {
        return;
    }
    if (m_count == kCapacity || m_serial == UINT64_MAX || (!m_visible && event.message != m_expected)) {
        m_failed = true;
        return;
    }
    m_expected = 0;
    event.injected = m_visible ? 0u : 1u;
    event.serial = ++m_serial;
    m_pending[(m_head + m_count) % kCapacity] = event;
    ++m_count;
}

bool Window::Next(Input& out) noexcept {
    out = {};
    if (!Healthy()) {
        return false;
    }
    const auto hwnd = static_cast<HWND>(m_handle);
    MSG msg{};
    for (uint32_t i = 0; !m_count && i < 64 && PeekMessageW(&msg, hwnd, 0, 0, PM_NOREMOVE); ++i) {
        if (msg.hwnd != hwnd || msg.message == WM_QUIT || !PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE) ||
            msg.hwnd != hwnd) {
            return false;
        }
        DispatchMessageW(&msg);
    }
    if (!Healthy()) {
        return false;
    }
    if (m_count) {
        out = m_pending[m_head];
        m_head = (m_head + 1) % kCapacity;
        --m_count;
    }
    return true;
}

bool Window::Send(uint32_t message, int32_t x, int32_t y, Input& out) noexcept {
    out = {};
    if (m_visible || !Healthy() || m_expected || m_count) {
        return false;
    }
    WPARAM key = 0;
    LPARAM data = 0;
    if (IsMouse(message)) {
        if (x < 0 || x >= kWidth || y < 0 || y >= kHeight) {
            return false;
        }
        key = message == WM_LBUTTONDOWN ? MK_LBUTTON : 0;
        data = MAKELPARAM(x, y);
    } else if (message == WM_KEYDOWN) {
        if (y != 0 || x < 0 || !IsGameKey(static_cast<WPARAM>(x))) {
            return false;
        }
        key = static_cast<WPARAM>(x);
        data = 1;
    } else if ((message != WM_CLOSE && message != WM_MOUSELEAVE && message != WM_KILLFOCUS &&
                message != WM_CAPTURECHANGED) ||
               x || y) {
        return false;
    }

    // The address is never supplied by the game. The same-thread call must
    // produce exactly one matching event before returning to the caller.
    m_expected = message;
    SendMessageW(static_cast<HWND>(m_handle), message, key, data);
    if (m_expected || m_count != 1 || !Next(out) || out.message != message || !out.injected ||
        (IsMouse(message) && (out.x != x || out.y != y)) || (message == WM_KEYDOWN && out.key != key)) {
        m_failed = true;
        return false;
    }
    return true;
}

bool Window::Close() noexcept {
    if (!m_module) {
        return true;
    }
    if (m_owner != GetCurrentThreadId() || (m_handle && !DestroyWindow(static_cast<HWND>(m_handle))) ||
        !UnregisterClassW(kClass, static_cast<HMODULE>(m_module))) {
        return false;
    }
    m_module = nullptr;
    m_owner = 0;
    return !m_failed;
}

} // namespace counter
