#include <stdint.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_ENTRY extern "C" __attribute__((used, visibility("default")))
static_assert(sizeof(void*) == 4);
#elif defined(_WIN32)
#define NOVA_ENTRY extern "C" __declspec(dllexport)
static_assert(sizeof(void*) == 8);
#else
#define NOVA_ENTRY extern "C" __attribute__((visibility("default")))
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
constexpr I32 kInitialX = 360;
constexpr I32 kInitialY = 640;
constexpr I32 kScorePerClick = 10;
constexpr I32 kStepXPerClick = 16;
constexpr I32 kFieldCount = 6;
constexpr I32 kI32Max = 0x7FFFFFFF;

static_assert(sizeof(I32) == 4);
static_assert(kMaxTicks > 0 && kMaxTicks < kI32Max);
static_assert(kMaxClicksPerTick > 0);
constexpr int64_t kMaxTotalClicks =
    static_cast<int64_t>(kMaxTicks) * static_cast<int64_t>(kMaxClicksPerTick);
static_assert(kMaxTotalClicks <= kI32Max);
static_assert(kMaxTotalClicks * static_cast<int64_t>(kScorePerClick) <= kI32Max);
static_assert(static_cast<int64_t>(kInitialX) + kMaxTotalClicks * static_cast<int64_t>(kStepXPerClick) <= kI32Max);

[[nodiscard]] constexpr bool CheckedAddI32(I32 lhs, I32 rhs, I32* out) noexcept {
    if (out == nullptr || lhs < 0 || rhs < 0) {
        return false;
    }
    if (rhs > kI32Max - lhs) {
        return false;
    }
    *out = lhs + rhs;
    return true;
}

[[nodiscard]] constexpr bool VerifyCheckedAddI32() noexcept {
    I32 value = 0;
    if (!CheckedAddI32(10, 20, &value) || value != 30) {
        return false;
    }
    if (CheckedAddI32(kI32Max, 1, &value)) {
        return false;
    }
    if (CheckedAddI32(-1, 1, &value) || CheckedAddI32(1, -1, &value)) {
        return false;
    }
    if (CheckedAddI32(1, 1, nullptr)) {
        return false;
    }
    return true;
}

static_assert(VerifyCheckedAddI32());

struct Snapshot {
    I32 tick = 0;
    I32 score = 0;
    I32 x = kInitialX;
    I32 y = kInitialY;
    I32 sequence = 0;
    I32 events = 0;
};

// Cost control A only. A script adapter replaces this handler, including idle ticks.
[[nodiscard]] bool ApplyHostA(Snapshot* state, I32 clicks) noexcept {
    if (state == nullptr || clicks < 0 || clicks > kMaxClicksPerTick) {
        return false;
    }
    Snapshot next = *state;
    for (I32 i = 0; i < clicks; ++i) {
        if (!CheckedAddI32(next.sequence, 1, &next.sequence) ||
            !CheckedAddI32(next.score, kScorePerClick, &next.score) ||
            !CheckedAddI32(next.x, kStepXPerClick, &next.x) ||
            !CheckedAddI32(next.events, 1, &next.events)) {
            return false;
        }
    }
    *state = next;
    return true;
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
    I32 expectedTick = 0;
    if (!CheckedAddI32(current.tick, 1, &expectedTick)) {
        return kLimit;
    }
    if (tick != expectedTick) {
        return kBadTick;
    }
    if (tick <= 0 || tick > kMaxTicks || clicks < 0 || clicks > kMaxClicksPerTick) {
        return kLimit;
    }

    Snapshot next = current;
    next.tick = tick;
    next.events = 0;
    if (!ApplyHostA(&next, clicks)) {
        return kLimit;
    }
    current = next;
    return 0;
}

NOVA_ENTRY I32 nova_read(I32 field) noexcept {
    if (!ready) {
        return kNotReady;
    }
    if (field < 0 || field >= kFieldCount) {
        return kUnknownField;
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
