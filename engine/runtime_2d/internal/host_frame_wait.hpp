#pragma once

#include <stdint.h>

namespace nova::runtime2d::detail {

// Host thread only. Count consecutive foreground callbacks without a presented frame.
// Switching between acquire and render is not progress. A new surface, a new device
// or a suspension ends this interval independently of any outstanding redraw.
class HostFrameWait {
public:
    void Reset() noexcept {
        m_startNs = 0u;
        m_lastNs = 0u;
        m_count = 0u;
    }

    // A duplicate size notification (including an insets-only update) is not a new surface.
    // Hosts reset separately on device replacement and suspension.
    void SetExtent(uint32_t width, uint32_t height) noexcept {
        if (width == m_width && height == m_height) return;
        Reset();
        m_width = width;
        m_height = height;
    }

    [[nodiscard]] bool ObserveBusy(uint64_t nowNs) noexcept {
        if (m_count == 0u || nowNs < m_lastNs) {
            m_startNs = nowNs;
            m_count = 0u;
        }
        m_lastNs = nowNs;
        if (m_count < UINT32_MAX) ++m_count;
        return Expired();
    }

    [[nodiscard]] bool Expired() const noexcept { return m_count >= 8u && ElapsedNs() >= 5000000000ull; }
    [[nodiscard]] uint64_t ElapsedNs() const noexcept { return m_lastNs - m_startNs; }
    [[nodiscard]] uint32_t Count() const noexcept { return m_count; }

private:
    uint64_t m_startNs = 0u;
    uint64_t m_lastNs = 0u;
    uint32_t m_count = 0u;
    uint32_t m_width = 0u;
    uint32_t m_height = 0u;
};

} // namespace nova::runtime2d::detail
