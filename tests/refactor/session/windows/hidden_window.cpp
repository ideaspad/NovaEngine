#include "hidden_window.hpp"

namespace rfobs {
namespace {
constexpr wchar_t kClass[] = L"NovaObservationPrivateSurface";
} // namespace

HiddenWindow::~HiddenWindow() {
    (void)Close();
}

bool HiddenWindow::Open(int width, int height) noexcept {
    const DPI_AWARENESS_CONTEXT dpi = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2;
    if (m_class ||
        (!SetProcessDpiAwarenessContext(dpi) && !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), dpi))) {
        return false;
    }
    m_module = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = Procedure;
    wc.hInstance = m_module;
    wc.lpszClassName = kClass;
    m_class = RegisterClassW(&wc);
    if (!m_class) {
        return false;
    }
    m_width = width;
    m_height = height;
    const int left = GetSystemMetrics(SM_XVIRTUALSCREEN) - width - 32;
    m_handle = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"Nova observation", WS_POPUP, left, 0,
                               width, height, nullptr, nullptr, m_module, this);
    return m_handle && Pump();
}

bool HiddenWindow::Isolated() const noexcept {
    DWORD process = 0;
    RECT client{};
    RECT outer{};
    return m_handle && !m_invalid && GetWindowThreadProcessId(m_handle, &process) == GetCurrentThreadId() &&
           process == GetCurrentProcessId() && !IsWindowVisible(m_handle) && GetFocus() != m_handle &&
           GetForegroundWindow() != m_handle && GetCapture() != m_handle && GetClientRect(m_handle, &client) &&
           client.right == m_width && client.bottom == m_height && GetWindowRect(m_handle, &outer) &&
           outer.right < GetSystemMetrics(SM_XVIRTUALSCREEN);
}

bool HiddenWindow::Resize(int width, int height) noexcept {
    if (!Isolated()) {
        return false;
    }
    m_width = width;
    m_height = height;
    return SetWindowPos(m_handle, nullptr, 0, 0, width, height, SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOMOVE) && Pump();
}

LRESULT CALLBACK HiddenWindow::Procedure(HWND window, UINT message, WPARAM key, LPARAM data) noexcept {
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(data);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    auto* self = reinterpret_cast<HiddenWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) {
        return DefWindowProcW(window, message, key, data);
    }
    switch (message) {
        case WM_MOUSEACTIVATE:
            return MA_NOACTIVATE;
        case WM_ACTIVATE:
            self->m_invalid |= LOWORD(key) != WA_INACTIVE;
            return 0;
        case WM_SHOWWINDOW:
            self->m_invalid |= key != 0;
            return 0;
        case WM_SETFOCUS:
        case WM_CLOSE:
            self->m_invalid = true;
            return 0;
        case WM_KEYDOWN:
        case WM_KEYUP:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONUP: {
            // No callbacks to the runtime during synchronous DXGI message dispatch.
            const bool pointer = message == WM_LBUTTONDOWN || message == WM_LBUTTONUP;
            if (message != self->m_expected || (!pointer && key != VK_SPACE)) {
                self->m_invalid = true;
                return 0;
            }
            self->m_expected = 0;
            self->m_received.message = message;
            nova::InputEdge& edge = self->m_received.edge;
            edge.injected = true;
            if (pointer) {
                edge.kind = message == WM_LBUTTONDOWN ? nova::InputKind::Capture : nova::InputKind::Uncapture;
                edge.code = 1;
                edge.x = static_cast<short>(LOWORD(data));
                edge.y = static_cast<short>(HIWORD(data));
                edge.hasPosition = true;
            } else {
                edge.kind = message == WM_KEYDOWN ? nova::InputKind::Press : nova::InputKind::Release;
            }
            return 0;
        }
        case WM_NCDESTROY:
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
    }
    return DefWindowProcW(window, message, key, data);
}

bool HiddenWindow::Pump() noexcept {
    MSG message{};
    for (uint32_t i = 0; i < 64 && PeekMessageW(&message, m_handle, 0, 0, PM_REMOVE); ++i) {
        if (message.hwnd != m_handle || message.message == WM_QUIT) {
            return false;
        }
        DispatchMessageW(&message);
    }
    return Isolated();
}

bool HiddenWindow::Send(nova::RuntimeToken runtime, UINT message, int x, int y, Event& event) noexcept {
    const bool pointer = message == WM_LBUTTONDOWN || message == WM_LBUTTONUP;
    if (!Isolated() || m_expected || x < 0 || y < 0 || x >= m_width || y >= m_height ||
        (!pointer && (x || y || (message != WM_KEYDOWN && message != WM_KEYUP)))) {
        return false;
    }
    m_expected = message;
    m_received = {};
    const WPARAM key = pointer ? (message == WM_LBUTTONDOWN ? MK_LBUTTON : 0) : VK_SPACE;
    const LPARAM data = pointer ? MAKELPARAM(x, y) : (message == WM_KEYDOWN ? 1 : 0xc0000001u);
    if (!PostMessageW(m_handle, message, key, data) || !Pump() || m_expected || m_received.message != message ||
        m_received.edge.x != x || m_received.edge.y != y) {
        return false;
    }
    nova::InputState state{};
    if (nova::QueryInput(runtime, state) != nova::Status::Ok || !state.focused || state.suspended) {
        return false;
    }
    event = m_received;
    event.edge.generation = state.generation;
    return nova::QueueInput(runtime, event.edge, event.serial) == nova::Status::Ok && event.serial;
}

bool HiddenWindow::Close() noexcept {
    if (m_handle && !DestroyWindow(m_handle)) {
        return false;
    }
    m_handle = nullptr;
    if (m_class && !UnregisterClassW(kClass, m_module)) {
        return false;
    }
    m_class = 0;
    return !m_invalid;
}
} // namespace rfobs
