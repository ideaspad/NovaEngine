#include "window.hpp"

#include <stdio.h>

namespace nova::win32 {
namespace {
constexpr wchar_t kClass[] = L"NovaLibraryD3D12";
// Indices are game input codes, shared with the browser host. Key and
// pointer masks are independent, so Left and pointer 1 can be held together.
constexpr WPARAM kKeys[] = {VK_SPACE, VK_LEFT, VK_RIGHT, VK_UP, VK_DOWN, 'Z', 'R', VK_RETURN, 'W', 'A', 'S', 'D'};
constexpr uint32_t kKeyCount = sizeof(kKeys) / sizeof(kKeys[0]);
static_assert(kKeyCount <= 64);

const char* Result(InputResult result) noexcept {
    switch (result) {
        case InputResult::Cancelled:
            return "cancelled";
        case InputResult::Ui:
            return "ui";
        case InputResult::Game:
            return "game";
        case InputResult::Ignored:
            return "ignored";
    }
    return "invalid";
}
} // namespace

bool Clock::Start() noexcept {
    LARGE_INTEGER rate{};
    LARGE_INTEGER origin{};
    if (!QueryPerformanceFrequency(&rate) || rate.QuadPart <= 0 ||
        static_cast<uint64_t>(rate.QuadPart) > UINT64_MAX / 1000000000 || !QueryPerformanceCounter(&origin) ||
        origin.QuadPart < 0) {
        return false;
    }
    m_frequency = static_cast<uint64_t>(rate.QuadPart);
    m_start = static_cast<uint64_t>(origin.QuadPart);
    return true;
}

uint64_t Clock::Now() const noexcept {
    LARGE_INTEGER sample{};
    if (!QueryPerformanceCounter(&sample) || sample.QuadPart < 0 || static_cast<uint64_t>(sample.QuadPart) < m_start) {
        return 0;
    }
    const uint64_t ticks = static_cast<uint64_t>(sample.QuadPart) - m_start;
    return (ticks / m_frequency) * 1000000000 + (ticks % m_frequency) * 1000000000 / m_frequency;
}

bool Window::Open() noexcept {
    const DPI_AWARENESS_CONTEXT awareness = DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2;
    if (!SetProcessDpiAwarenessContext(awareness) &&
        !AreDpiAwarenessContextsEqual(GetThreadDpiAwarenessContext(), awareness)) {
        return false;
    }
    m_module = GetModuleHandleW(nullptr);
    WNDCLASSW wc{};
    wc.lpfnWndProc = Procedure;
    wc.hInstance = m_module;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    m_class = RegisterClassW(&wc);
    RECT outer{0, 0, kWidth, kHeight};
    constexpr DWORD kStyle = WS_OVERLAPPEDWINDOW;
    if (!m_module || !m_class || !AdjustWindowRectExForDpi(&outer, kStyle, FALSE, 0, GetDpiForSystem())) {
        return false;
    }
    m_handle = CreateWindowExW(0, kClass, L"Nova", kStyle, CW_USEDEFAULT, CW_USEDEFAULT, outer.right - outer.left,
                               outer.bottom - outer.top, nullptr, nullptr, m_module, this);
    RECT size{};
    if (!m_handle || !GetClientRect(m_handle, &size)) {
        return false;
    }
    // A monitor chosen by Windows can have a different DPI from the primary.
    if (size.right != static_cast<LONG>(kWidth) || size.bottom != static_cast<LONG>(kHeight)) {
        outer = {0, 0, kWidth, kHeight};
        if (!AdjustWindowRectExForDpi(&outer, kStyle, FALSE, 0, GetDpiForWindow(m_handle)) ||
            !SetWindowPos(m_handle, nullptr, 0, 0, outer.right - outer.left, outer.bottom - outer.top,
                          SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE)) {
            return false;
        }
    }
    ShowWindow(m_handle, SW_SHOWNORMAL);
    return IsWindowVisible(m_handle) && GetClientRect(m_handle, &size) && size.right == static_cast<LONG>(kWidth) &&
           size.bottom == static_cast<LONG>(kHeight);
}

bool Window::Close() noexcept {
    m_closing = true;
    if (m_handle) {
        DropCapture(m_handle);
        if (!DestroyWindow(m_handle)) {
            return false;
        }
        m_handle = nullptr;
    }
    return !m_class || UnregisterClassW(kClass, m_module);
}

void Window::DropCapture(HWND window) noexcept {
    // ReleaseCapture can synchronously dispatch WM_CAPTURECHANGED.
    m_capturing = false;
    if (GetCapture() == window && !ReleaseCapture()) {
        m_failed = true;
    }
}

// DXGI may dispatch synchronous window messages inside Present or Resize.
// Only copy their data here. Runtime entry is always deferred until idle.
void Window::Record(HWND window, UINT message, Type type, bool active, LPARAM position, uint32_t keyCode) noexcept {
    if (m_closing || (m_overflow && type != Type::Close)) {
        return;
    }
    // A modal sizing loop can deliver many adjacent resize notifications.
    // Preserve every minimize/restore transition and input ordering.
    if (type == Type::Size && m_count && m_events[m_count - 1].type == Type::Size &&
        m_events[m_count - 1].active == active) {
        --m_count;
    }
    // Poll limits posted traffic. Synchronous messages can still exhaust
    // the local buffer. Never retain only half a press/release pair. Cancel
    // the generation at the next safe boundary and reconcile native state.
    if (m_count == sizeof(m_events) / sizeof(m_events[0])) {
        m_count = 0;
        m_deferred = 0;
        m_overflow = true;
        if (type != Type::Close) {
            type = Type::Cancel;
        }
    }
    RECT client{};
    if (!GetClientRect(window, &client) || client.right < 0 || client.bottom < 0) {
        m_failed = true;
        return;
    }
    Event& event = m_events[m_count++];
    event = {type,
             active,
             static_cast<uint32_t>(client.right),
             static_cast<uint32_t>(client.bottom),
             static_cast<short>(LOWORD(position)),
             static_cast<short>(HIWORD(position)),
             message,
             GetDpiForWindow(window),
             m_clock.Now(),
             ++m_sequence,
             keyCode};
}

LRESULT CALLBACK Window::Procedure(HWND window, UINT message, WPARAM key, LPARAM data) noexcept {
    if (message == WM_NCCREATE) {
        const CREATESTRUCTW* create = reinterpret_cast<const CREATESTRUCTW*>(data);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
    }
    Window* self = reinterpret_cast<Window*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (!self) {
        return DefWindowProcW(window, message, key, data);
    }
    switch (message) {
#if NOVA_LIBRARY_DEVELOPMENT
        // Read-only local diagnostics. Do not expose addresses, accept buffers,
        // or call into the application from a synchronous window message.
        case WM_APP + 0x113:
            if (data != 0) {
                return 0;
            }
            if (key == 1) {
                return 0x4e4f5601;
            }
            if (key == 2) {
                return static_cast<LRESULT>(self->m_present > 0x7fffffff ? 0x7fffffff : self->m_present);
            }
            return 0;
#endif
        case WM_CLOSE:
            // Keep the HWND alive through the final device drain.
            self->Record(window, message, Type::Close);
            self->m_closing = true;
            return 0;
        case WM_NCDESTROY:
            SetWindowLongPtrW(window, GWLP_USERDATA, 0);
            break;
        case WM_SETFOCUS:
        case WM_KILLFOCUS:
            self->Record(window, message, Type::Focus, message == WM_SETFOCUS);
            if (message == WM_KILLFOCUS) {
                self->DropCapture(window);
            }
            break;
        case WM_SHOWWINDOW:
            self->Record(window, message, Type::Hide, !key);
            break;
        case WM_SIZE:
            self->Record(window, message, Type::Size, key == SIZE_MINIMIZED);
            if (key == SIZE_MINIMIZED) {
                self->DropCapture(window);
            }
            return 0;
        case WM_DPICHANGED: {
            const RECT* target = reinterpret_cast<const RECT*>(data);
            if (!target || !SetWindowPos(window, nullptr, target->left, target->top, target->right - target->left,
                                         target->bottom - target->top, SWP_NOACTIVATE | SWP_NOZORDER)) {
                self->m_failed = true;
            }
            return 0;
        }
        case WM_KEYDOWN:
        case WM_KEYUP:
            for (uint32_t code = 0; code < kKeyCount; ++code) {
                if (key != kKeys[code]) {
                    continue;
                }
                if (message == WM_KEYUP || !(data & (1u << 30))) {
                    self->Record(window, message, Type::Key, message == WM_KEYDOWN, 0, code);
                }
                return 0;
            }
            break;
        case WM_LBUTTONDOWN:
            if (GetFocus() == window && !IsIconic(window)) {
                SetCapture(window);
                self->m_capturing = GetCapture() == window;
                if (!self->m_capturing) {
                    self->m_failed = true;
                }
            }
            self->Record(window, message, Type::Pointer, true, data);
            return 0;
        case WM_LBUTTONUP:
            self->Record(window, message, Type::Pointer, false, data);
            self->DropCapture(window);
            return 0;
        case WM_CAPTURECHANGED:
            if (self->m_capturing) {
                self->m_capturing = false;
                self->Record(window, message, Type::Cancel);
            }
            break;
        case WM_CANCELMODE:
            self->Record(window, message, Type::Cancel);
            self->DropCapture(window);
            break;
    }
    return DefWindowProcW(window, message, key, data);
}

bool Window::Poll() noexcept {
    MSG message{};
    for (uint32_t i = 0; i < 32 && m_count < sizeof(m_events) / sizeof(m_events[0]); ++i) {
        if (!PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            break;
        }
        if (message.message == WM_QUIT) {
            Record(m_handle, WM_QUIT, Type::Close);
            m_closing = true;
            break;
        }
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    return !m_failed;
}

bool Window::Wait(DWORD delayMs) const noexcept {
    return MsgWaitForMultipleObjectsEx(0, nullptr, delayMs, QS_ALLINPUT, MWMO_INPUTAVAILABLE) != WAIT_FAILED;
}

bool Window::Read(RuntimeToken runtime) noexcept {
    for (;;) {
        InputReceipt receipt{};
        const Status status = TakeInputReceipt(runtime, receipt);
        if (status == Status::Pending) {
            return true;
        }
        if (status != Status::Ok || receipt.serial != m_received + 1 || receipt.frame.runtime != runtime) {
            return false;
        }
        ++m_received;
        printf("WIN_RECEIPT serial=%llu frame=%llu result=%s id=%u runtimeGeneration=%u\n", receipt.serial,
               receipt.frame.frameId, Result(receipt.result), runtime.id, runtime.generation);
    }
}

Status Window::Route(RuntimeToken runtime, const Event& event) noexcept {
    InputState state{};
    if (QueryInput(runtime, state) != Status::Ok) {
        return Status::Failed;
    }
    const bool pointer = event.type == Type::Pointer;
    const uint32_t code = pointer ? 1u : event.keyCode;
    const InputKind kind = pointer ? (event.active ? InputKind::Capture : InputKind::Uncapture)
                                   : (event.active ? InputKind::Press : InputKind::Release);
    const char* action = pointer ? (event.active ? "capture" : "uncapture") : (event.active ? "press" : "release");
    const uint64_t mask = pointer ? state.captured : state.pressed;
    const bool duplicate = state.focused && ((mask & (uint64_t{1} << code)) != 0) == event.active;
    uint64_t serial = 0;
    // With PMv2 the signed mouse coordinates are already client pixels.
    // Keep out-of-bounds positions when releasing a captured pointer.
    const InputEdge edge{state.generation, kind, code, false, event.x, event.y, pointer};
    Status status = duplicate ? Status::Stale : QueueInput(runtime, edge, serial);
    if (status == Status::Capacity) {
        const uint64_t received = m_received;
        if (!Read(runtime) || m_submitted == UINT64_MAX) {
            return Status::Failed;
        }
        if (received != m_received) {
            status = QueueInput(runtime, edge, serial);
        }
        if (status == Status::Capacity) {
            return status;
        }
    }
    printf("WIN_INPUT event=%llu ns=%llu message=%u action=%s code=%u serial=%llu generation=%llu status=%u "
           "x=%d y=%d width=%u height=%u dpi=%u\n",
           event.sequence, event.stampNs, event.message, action, code, serial, state.generation,
           static_cast<unsigned>(status), event.x, event.y, event.width, event.height, event.dpi);
    if (status == Status::Ok) {
        return serial == ++m_submitted ? Status::Ok : Status::Failed;
    }
    // A release arriving after focus cancellation belongs to a retired edge.
    return (duplicate || (!state.focused && status == Status::Unavailable)) ? Status::Ok : Status::Failed;
}

bool Window::Sync(RuntimeToken runtime, const Event& event) noexcept {
    InputState before{};
    if (QueryInput(runtime, before) != Status::Ok) {
        return false;
    }
    switch (event.type) {
        case Type::Focus:
            m_focused = event.active;
            break;
        case Type::Hide:
            m_hidden = event.active;
            break;
        case Type::Size:
            if (m_minimized && !event.active) {
                ++m_restores;
            }
            m_minimized = event.active || !event.width || !event.height;
            m_width = event.width;
            m_height = event.height;
            printf("WIN_SIZE event=%llu ns=%llu message=%u minimized=%u width=%u height=%u dpi=%u present=%llu "
                   "submitted=%llu\n",
                   event.sequence, event.stampNs, event.message, m_minimized ? 1u : 0u, m_width, m_height, event.dpi,
                   m_present, m_draws);
            break;
        case Type::Close:
            m_focused = false;
            break;
        case Type::Cancel:
            break;
        default:
            return false;
    }
    const bool active = Active();
    const bool cancel = event.type == Type::Cancel;
    // A stolen capture invalidates pending edges, but keeps the window active.
    // Deactivation suspends frames and resets elapsedNs on the next resume.
    if ((cancel && before.focused && SetFocus(runtime, false) != Status::Ok) ||
        (active == before.suspended && SetSuspended(runtime, !active) != Status::Ok) ||
        (active && (!before.focused || cancel) && SetFocus(runtime, true) != Status::Ok)) {
        return false;
    }
    InputState after{};
    if (QueryInput(runtime, after) != Status::Ok || after.focused != active || after.suspended == active) {
        return false;
    }
    if ((!active || cancel) && before.focused) {
        printf("WIN_CANCEL event=%llu ns=%llu message=%u pressed=%u captured=%u pressedMask=%llu capturedMask=%llu "
               "generation=%llu clearedPressed=%llu clearedCaptured=%llu\n",
               event.sequence, event.stampNs, event.message, before.pressed ? 1u : 0u, before.captured ? 1u : 0u,
               before.pressed, before.captured, after.generation, after.pressed, after.captured);
        if (after.pressed || after.captured || !Read(runtime)) {
            return false;
        }
    }
    printf("WIN_FOCUS event=%llu ns=%llu message=%u focused=%u suspended=%u generation=%llu hidden=%u minimized=%u "
           "present=%llu submitted=%llu\n",
           event.sequence, event.stampNs, event.message, after.focused ? 1u : 0u, after.suspended ? 1u : 0u,
           after.generation, m_hidden ? 1u : 0u, m_minimized ? 1u : 0u, m_present, m_draws);
    return true;
}

bool Window::Apply(RuntimeToken runtime) noexcept {
    if (m_overflow) {
        DropCapture(m_handle);
        fprintf(stderr, "WIN_OVERFLOW event=%llu action=cancel\n", m_sequence);
        m_overflow = false;
    }
    // Compact unaccepted edges in place. A focus/capture loss or close
    // invalidates the deferred tail as well as the runtime's accepted input.
    m_deferred = 0;
    for (uint32_t i = 0; i < m_count; ++i) {
        const Event& event = m_events[i];
        const bool edge = event.type == Type::Key || event.type == Type::Pointer;
        if (edge) {
            const Status status = m_deferred ? Status::Capacity : Route(runtime, event);
            if (status == Status::Capacity) {
                m_events[m_deferred++] = event;
            } else if (status != Status::Ok) {
                return false;
            }
        } else {
            if (!Sync(runtime, event)) {
                return false;
            }
            if (!Active() || event.type == Type::Cancel) {
                m_deferred = 0;
            }
        }
    }
    m_count = m_deferred;
    if (m_closing) {
        return !m_failed;
    }
    // Catch changes made without WM_SHOWWINDOW (e.g. SWP_HIDEWINDOW).
    RECT client{};
    if (!GetClientRect(m_handle, &client) || client.right < 0 || client.bottom < 0) {
        return false;
    }
    const bool minimized = IsIconic(m_handle) || !client.right || !client.bottom;
    if (minimized != m_minimized || m_width != static_cast<uint32_t>(client.right) ||
        m_height != static_cast<uint32_t>(client.bottom)) {
        Record(m_handle, 0, Type::Size, minimized);
    }
    const bool hidden = !IsWindowVisible(m_handle);
    if (hidden != m_hidden) {
        Record(m_handle, 0, Type::Hide, hidden);
    }
    const bool focused = GetFocus() == m_handle;
    if (focused != m_focused) {
        Record(m_handle, 0, Type::Focus, focused);
    }
    return !m_failed;
}
} // namespace nova::win32
