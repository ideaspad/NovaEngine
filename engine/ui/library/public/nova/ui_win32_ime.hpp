#pragma once

#include <nova/ui_controls.hpp>

namespace nova::ui::layout {
// Borrow the owning thread's HWND as void*. The host calls this on a current
// keyboard request after layout or focus changes. Position the composition and
// candidate windows in client pixels. No keyboard is opened or input mode changed.
[[nodiscard]] Status PositionWin32Ime(void* window, const KeyboardState& keyboard) noexcept;

enum class ImeText : uint32_t { Preedit, Result };

struct ImeReply {
    Status status = Status::Ok;
    bool handled = false; // When true, return 0 without forwarding to DefWindowProc.
};

// One instance per HWND. Controls and the window must outlive this adapter.
// Dispatch on their owner thread. Pass WM_IME_STARTCOMPOSITION before text
// and keep forwarding WM_IME_ENDCOMPOSITION even after a result or focus loss.
class Win32Ime final {
public:
    Win32Ime(Controls& controls, void* window) noexcept;
    Win32Ime(const Win32Ime&) = delete;
    Win32Ime& operator=(const Win32Ime&) = delete;

    [[nodiscard]] ImeReply Message(uint32_t message, uintptr_t wParam, intptr_t lParam) noexcept;
    // For hosts that already obtained the UTF-16 payload. Supply the token
    // captured at start, never look up a new owner for a delayed callback.
    // The range is borrowed only for this call. Empty preedit cancels. A
    // rejected payload does not consume the token or commit partial text.
    [[nodiscard]] Status Text(uint64_t token, ImeText kind, const wchar_t* data, uint32_t units) noexcept;

private:
    [[nodiscard]] Status Read(uint32_t flags) noexcept;

    Controls& m_controls;
    void* m_window;
    uint64_t m_token = 0;
    uint64_t m_echo = 0;
};
} // namespace nova::ui::layout
