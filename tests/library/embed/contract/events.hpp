#pragma once

#include <stddef.h>
#include <stdint.h>

namespace nova::sample {

// Log acquisition as soon as ownership transfers, even if preparation fails.
// Cancel and Drain describe the whole host, not one notification per module.
enum class Event : uint8_t { PrepareA, PrepareB, EnterApp, Cancel, Drain, CleanupApp, ReleaseB, ReleaseA };

inline constexpr Event kFailB[] = {
    Event::PrepareA, Event::PrepareB, Event::Cancel, Event::Drain, Event::ReleaseB, Event::ReleaseA
};
inline constexpr Event kStopInApp[] = {
    Event::PrepareA, Event::PrepareB, Event::EnterApp, Event::Cancel, Event::Drain,
    Event::CleanupApp, Event::ReleaseB, Event::ReleaseA
};

class EventLog {
public:
    [[nodiscard]] bool Push(Event event) noexcept {
        if (m_count == sizeof(m_events) / sizeof(Event)) {
            m_overflow = true;
            return false;
        }
        m_events[m_count++] = event;
        return true;
    }

    template<size_t N>
    [[nodiscard]] bool Matches(const Event (&expected)[N]) const noexcept {
        if (m_overflow || m_count != N) {
            return false;
        }
        for (size_t i = 0; i < N; ++i) {
            if (m_events[i] != expected[i]) {
                return false;
            }
        }
        return true;
    }

private:
    Event m_events[8]{};
    size_t m_count = 0;
    bool m_overflow = false;
};

} // namespace nova::sample
