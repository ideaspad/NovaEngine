#include <stdint.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_ENTRY extern "C" __attribute__((used, visibility("default")))
static_assert(sizeof(void*) == 4);
#else
#define NOVA_ENTRY extern "C" __declspec(dllexport)
static_assert(sizeof(void*) == 8);
#endif

namespace nova::probe {
namespace {
using I32 = int32_t;
constexpr I32 kNotReady = -1;
constexpr I32 kBadTick = -2;
constexpr I32 kLimit = -3;
constexpr I32 kUnknownField = -4;
constexpr I32 kMaxTicks = 3600;
constexpr I32 kMaxClicksPerTick = 32;

struct Snapshot {
    I32 tick = 0;
    I32 score = 0;
    I32 x = 360;
    I32 y = 640;
    I32 sequence = 0;
    I32 events = 0;
};

// Cost control A only. A script adapter replaces this handler, including idle ticks.
void ApplyHostA(Snapshot& state, I32 clicks) noexcept {
    for (I32 i = 0; i < clicks; ++i) {
        ++state.sequence;
        state.score += 10;
        state.x += 16;
        ++state.events;
    }
}

// The v1 test shell runs one session on its owner thread.
Snapshot current;
bool ready = false;
} // namespace

NOVA_ENTRY I32 nova_reset() noexcept {
    current = {};
    ready = true;
    return 0;
}

NOVA_ENTRY I32 nova_step(I32 tick, I32 clicks) noexcept {
    // Preserve error precedence and leave the previous snapshot intact on rejection.
    if (!ready) {
        return kNotReady;
    }
    if (tick != current.tick + 1) {
        return kBadTick;
    }
    if (tick > kMaxTicks || clicks < 0 || clicks > kMaxClicksPerTick) {
        return kLimit;
    }

    current.tick = tick;
    current.events = 0;
    ApplyHostA(current, clicks);
    return 0;
}

NOVA_ENTRY I32 nova_read(I32 field) noexcept {
    if (!ready) {
        return kNotReady;
    }
    switch (field) {
        case 0:
            return current.tick;
        case 1:
            return current.score;
        case 2:
            return current.x;
        case 3:
            return current.y;
        case 4:
            return current.sequence;
        case 5:
            return current.events;
        default:
            return kUnknownField;
    }
}
} // namespace nova::probe
