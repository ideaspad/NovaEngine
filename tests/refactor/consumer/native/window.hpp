#pragma once

#include <stdint.h>

namespace counter {

// Client pixels for mouse messages, virtual key for WM_KEYDOWN. The sequence
// is local to this window. Zero message and serial mean no pending input.
struct Input {
    uint32_t message = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t key = 0;
    uint64_t serial = 0;
    uint32_t injected = 0;
};

// Single owner thread, from Open through Close. Release the display before
// Close. WM_CLOSE is delivered to the game while the HWND is still valid.
class Window {
public:
    Window() = default;
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;
    ~Window();

    [[nodiscard]] bool Open(bool visible) noexcept;
    [[nodiscard]] void* Handle() const noexcept {
        return m_handle;
    }

    // Nonblocking. Only a hidden window accepts Send. Use client x/y for the
    // mouse or x=virtual key and y=0 for WM_KEYDOWN. Ignore out on failure.
    [[nodiscard]] bool Next(Input& out) noexcept;
    [[nodiscard]] bool Send(uint32_t message, int32_t x, int32_t y, Input& out) noexcept;
    [[nodiscard]] bool Close() noexcept;

private:
    struct Native;
    [[nodiscard]] bool Healthy() const noexcept;
    void Push(Input event) noexcept;

    static constexpr uint32_t kCapacity = 32;
    void* m_handle = nullptr;
    void* m_module = nullptr;
    uint32_t m_owner = 0;
    bool m_visible = false;
    bool m_failed = false;
    bool m_tracking = false;
    uint32_t m_expected = 0;
    uint64_t m_serial = 0;
    uint32_t m_head = 0;
    uint32_t m_count = 0;
    Input m_pending[kCapacity]{};
};

} // namespace counter
