// Cost control for the no-script cells only.
#include "../script/host_state.hpp"
#include <limits.h>
#include <stdint.h>

namespace {
using namespace nova::script_probe;

HostState state{};
int32_t total = 0;

bool CheckedAddI32(int32_t a, int32_t b, int32_t& out) noexcept {
    const int64_t sum = int64_t(a) + int64_t(b);
    if (sum < int64_t(INT32_MIN) || sum > int64_t(INT32_MAX)) {
        return false;
    }
    out = int32_t(sum);
    return true;
}
} // namespace

extern "C" int nova_reset() {
    state = {};
    total = 0;
    return kOk;
}

extern "C" int nova_step(int tick, int clicks) {
    if (state.tick < 0 || state.tick == INT32_MAX || tick != state.tick + 1) {
        return kBadTick;
    }
    if (clicks < 0 || clicks > kMaxClicksPerTick || tick > kMaxTicks) {
        return kLimit;
    }
    int32_t nextActionSeq = 0;
    int32_t nextTotal = 0;
    int32_t nextScore = 0;
    int32_t nextX = 0;
    const int32_t clickDelta = int32_t(clicks);
    if (!CheckedAddI32(state.actionSeq, clickDelta, nextActionSeq) ||
        !CheckedAddI32(total, clickDelta, nextTotal) ||
        !CheckedAddI32(state.score, clickDelta * 10, nextScore) ||
        !CheckedAddI32(state.x, clickDelta * 16, nextX)) {
        return kLimit;
    }
    state.tick = int32_t(tick);
    state.actionSeq = nextActionSeq;
    state.events = clickDelta;
    total = nextTotal;
    state.score = nextScore;
    state.x = nextX;
    return kOk;
}

extern "C" int nova_read(int field) {
    const int32_t values[] = {state.tick, state.score, state.x, state.y, state.actionSeq, state.events};
    constexpr int kFieldCount = int(sizeof(values) / sizeof(values[0]));
    return (field >= 0 && field < kFieldCount) ? int(values[field]) : kUnknownField;
}

extern "C" int nova_event_count() { return int(total); }

extern "C" int nova_shutdown() {
    state = {};
    total = 0;
    return kOk;
}
