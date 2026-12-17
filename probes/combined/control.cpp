// Cost control for the no-script cells only.
#include "../script/host_state.hpp"
namespace {
nova::script_probe::HostState state;
int total;
}
extern "C" int nova_reset() {
    state = {};
    total = 0;
    return 0;
}
extern "C" int nova_step(int tick, int clicks) {
    if (tick != state.tick + 1) {
        return -2;
    }
    if (clicks < 0 || clicks > 32 || tick > 3600) {
        return -3;
    }
    state.tick = tick;
    state.actionSeq += clicks;
    state.events = clicks;
    total += clicks;
    state.score += 10 * clicks;
    state.x += 16 * clicks;
    return 0;
}
extern "C" int nova_read(int field) {
    const int values[] = {state.tick, state.score, state.x, state.y, state.actionSeq, state.events};
    return field >= 0 && field < 6 ? values[field] : -4;
}
extern "C" int nova_event_count() { return total; }
extern "C" int nova_shutdown() { return 0; }
