#pragma once

#include <nova/frame.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace nova::win32 {
#if defined(NOVA_GAME_PORTRAIT)
inline constexpr uint32_t kWidth = 432;
inline constexpr uint32_t kHeight = 720;
#else
inline constexpr uint32_t kWidth = 640;
inline constexpr uint32_t kHeight = 360;
#endif

class Clock {
public:
    [[nodiscard]] bool Start() noexcept;
    [[nodiscard]] uint64_t Now() const noexcept;
    [[nodiscard]] uint64_t Frequency() const noexcept {
        return m_frequency;
    }

private:
    uint64_t m_frequency = 0;
    uint64_t m_start = 0;
};

class Window {
public:
    explicit Window(const Clock& clock) noexcept : m_clock(clock) {}
    Window(const Window&) = delete;
    Window& operator=(const Window&) = delete;

    [[nodiscard]] bool Open() noexcept;
    [[nodiscard]] bool Close() noexcept;
    [[nodiscard]] bool Poll() noexcept;
    [[nodiscard]] bool Apply(RuntimeToken runtime) noexcept;
    [[nodiscard]] bool Read(RuntimeToken runtime) noexcept;
    [[nodiscard]] bool Wait(DWORD delayMs) const noexcept;

    void Observe(uint64_t presented, uint64_t submitted) noexcept {
        m_present = presented;
        m_draws = submitted;
    }

    [[nodiscard]] HWND Handle() const noexcept {
        return m_handle;
    }
    [[nodiscard]] bool Closing() const noexcept {
        return m_closing;
    }
    [[nodiscard]] bool Active() const noexcept {
        return m_focused && !m_hidden && !m_minimized;
    }
    [[nodiscard]] bool Changed() const noexcept {
        // Deferred edges need a frame to free space before the next Apply.
        return m_count != m_deferred || m_closing || m_failed;
    }
    [[nodiscard]] uint32_t Width() const noexcept {
        return m_width;
    }
    [[nodiscard]] uint32_t Height() const noexcept {
        return m_height;
    }
    [[nodiscard]] uint64_t Sequence() const noexcept {
        return m_sequence;
    }
    [[nodiscard]] uint64_t Restores() const noexcept {
        return m_restores;
    }
    [[nodiscard]] uint64_t Submitted() const noexcept {
        return m_submitted;
    }
    [[nodiscard]] uint64_t Received() const noexcept {
        return m_received;
    }

private:
    enum class Type { Focus, Hide, Size, Cancel, Key, Pointer, Close };
    struct Event {
        Type type = Type::Focus;
        bool active = false;
        uint32_t width = 0;
        uint32_t height = 0;
        int x = 0;
        int y = 0;
        UINT message = 0;
        UINT dpi = 0;
        uint64_t stampNs = 0;
        uint64_t sequence = 0;
        uint32_t keyCode = 0;
    };

    static LRESULT CALLBACK Procedure(HWND window, UINT message, WPARAM key, LPARAM data) noexcept;
    void Record(HWND window, UINT message, Type type, bool active = true, LPARAM position = 0,
                uint32_t keyCode = 0) noexcept;
    void DropCapture(HWND window) noexcept;
    [[nodiscard]] Status Route(RuntimeToken runtime, const Event& event) noexcept;
    [[nodiscard]] bool Sync(RuntimeToken runtime, const Event& event) noexcept;

    const Clock& m_clock;
    HINSTANCE m_module = nullptr;
    HWND m_handle = nullptr;
    ATOM m_class = 0;
    bool m_closing = false;
    bool m_failed = false;
    bool m_overflow = false;
    bool m_capturing = false;
    bool m_focused = false;
    bool m_minimized = false;
    bool m_hidden = true;
    uint32_t m_width = 0;
    uint32_t m_height = 0;
    uint64_t m_sequence = 0;
    uint64_t m_present = 0;
    uint64_t m_draws = 0;
    uint64_t m_restores = 0;
    uint64_t m_submitted = 0;
    uint64_t m_received = 0;
    uint32_t m_count = 0;
    uint32_t m_deferred = 0;
    Event m_events[128]{};
};
} // namespace nova::win32
