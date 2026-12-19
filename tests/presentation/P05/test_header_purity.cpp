// Standalone public header purity probe for P05 (ADR-0012 / CPP_STYLE §7).
// Verifies that all P05 headers compile cleanly with zero STL containers, -fno-exceptions, -fno-rtti.

#include "presentation_time.hpp"

int main() {
    using namespace nova::presentation::time;
    WorldClockController clock;
    WorldClockConfig cfg{};
    cfg.session = 1u;
    cfg.worldKey = nova::presentation::contract::WorldKey::Pack(1u, 1u).raw;
    const nova::Result<void> init = clock.Initialize(cfg);
    return init.IsOk() ? 0 : 1;
}
