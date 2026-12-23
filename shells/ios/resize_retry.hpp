#pragma once

#include "sequence/error.hpp"

#include <math.h>
#include <stddef.h>
#include <stdint.h>

namespace nova::ios_host {

// Reconfigure retires one view and one texture per image. Wait only when
// completion of outstanding submissions can free the missing queue entries.
class ResizeRetry {
public:
    template<class Device>
    [[nodiscard]] bool WaitForDrain(const Device& device, uint32_t imageCount, ErrorCode code,
                                    double seconds) noexcept {
        if (code != ErrorCode::OutOfCapacity || device.IsLost() || !imageCount ||
            !isfinite(seconds) || seconds < 0.0) return false;
        const auto token = device.LastSubmittedToken();
        if (!token.IsValid() || device.CompletedSubmissionValue() >= token.value) return false;
        const auto& queue = device.GetDeferredDeletionQueue();
        const size_t capacity = queue.Capacity();
        if (imageCount > capacity / 2u) return false;
        const size_t pending = queue.PendingCount();
        if (pending > capacity || pending <= capacity - 2u * static_cast<size_t>(imageCount)) return false;
        if (!m_deferrals) m_started = seconds;
        // Match the first-display timeout. Bound repeated timestamps as well.
        if (seconds < m_started || seconds - m_started >= 3.0 || m_deferrals >= 360u) return false;
        ++m_deferrals;
        return true;
    }

    void Reset() noexcept { m_deferrals = 0; }

private:
    double m_started = 0;
    uint32_t m_deferrals = 0;
};

} // namespace nova::ios_host
