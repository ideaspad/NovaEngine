#pragma once

namespace nova::runtime2d {
class Runtime2DApp;
}

namespace nova::native {

// Driven exclusively by a successful, interactive display frame. Keeping no
// queued callbacks avoids retaining an app or HUD across a failed first reset.
struct ArenaClock {
    double next = 0;
    unsigned interval = 0;

    [[nodiscard]] bool Due(double now) noexcept {
        if (!next) {
            next = now + 0.2;
            return false;
        }
        if (now < next) return false;
        next = now + 0.2;
        ++interval;
        return true;
    }
};

void TickArena(runtime2d::Runtime2DApp& app, double timestamp) noexcept;

} // namespace nova::native
