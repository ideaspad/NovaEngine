#pragma once

#include <nova/frame.hpp>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

namespace rfobs {
struct Event {
    UINT message = 0;
    nova::InputEdge edge{};
    uint64_t serial = 0;
};

// One private, invisible HWND. Pump only on the owning thread between application frames.
class HiddenWindow {
public:
    HiddenWindow() = default;
    HiddenWindow(const HiddenWindow&) = delete;
    HiddenWindow& operator=(const HiddenWindow&) = delete;
    ~HiddenWindow();

    [[nodiscard]] bool Open(int width, int height) noexcept;
    [[nodiscard]] bool Resize(int width, int height) noexcept;
    [[nodiscard]] bool Isolated() const noexcept;
    [[nodiscard]] bool Pump() noexcept;
    [[nodiscard]] bool Send(nova::RuntimeToken runtime, UINT message, int x, int y, Event& event) noexcept;
    [[nodiscard]] bool Close() noexcept;
    HWND Handle() const noexcept {
        return m_handle;
    }

private:
    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM key, LPARAM data) noexcept;
    HINSTANCE m_module = nullptr;
    HWND m_handle = nullptr;
    ATOM m_class = 0;
    int m_width = 0;
    int m_height = 0;
    UINT m_expected = 0;
    Event m_received{};
    bool m_invalid = false;
};
} // namespace rfobs
