#include "hardware_input.hpp"
#include <stdio.h>

using namespace nova;
using namespace nova::ios_host;
using Key = input::PhysicalKey;
using Phase = HardwareInput::Phase;

struct Receiver {
    bool full = false;
    bool down = false;
    bool repeat = false;
    bool cancel = false;
    uint32_t code = 0, modifiers = 0, calls = 0;
    float x = 0, y = 0;

    bool FeedKeyWithModifiers(uint32_t key, bool pressed, bool repeated, uint32_t mods, uint64_t) noexcept {
        ++calls;
        code = key;
        down = pressed;
        repeat = repeated;
        modifiers = mods;
        return !full;
    }
    input::EventKind lastTouch{};
    uint64_t lastTouchId = 0;
    bool FeedTouch(input::EventKind kind, float, float, uint64_t id, uint64_t) noexcept {
        ++calls;
        lastTouch = kind;
        lastTouchId = id;
        return !full;
    }
    bool FeedPointerButton(uint32_t button, bool pressed, float px, float py, uint64_t id, uint64_t) noexcept {
        ++calls;
        code = button;
        down = pressed;
        x = px;
        y = py;
        cancel = false;
        return !full && id == 1u;
    }
    bool FeedPointerCancel(uint64_t id, float px, float py, uint64_t us, bool touch, uint32_t button) noexcept {
        const bool ok = FeedPointerButton(button, false, px, py, id, us);
        cancel = true;
        return ok && !touch;
    }
};

#define CHECK(c) do { if (!(c)) { printf("line %d: %s\n", __LINE__, #c); return 1; } } while (false)

int main() {
    static_assert(KeyFromHid(0x1a) == Key::KeyW && KeyFromHid(0x1d) == Key::KeyZ);
    static_assert(KeyFromHid(0x0d) == Key::KeyJ && KeyFromHid(0x0e) == Key::KeyK);
    static_assert(KeyFromHid(0x52) == Key::ArrowUp && KeyFromHid(0x51) == Key::ArrowDown);
    static_assert(KeyFromHid(0x50) == Key::ArrowLeft && KeyFromHid(0x4f) == Key::ArrowRight);
    static_assert(KeyFromHid(0x2c) == Key::Space && KeyFromHid(0x29) == Key::Escape);
    static_assert(KeyFromHid(0x2d) == Key::Minus && KeyFromHid(0x2e) == Key::Equal);
    static_assert(KeyFromHid(0x28) == Key::Enter && KeyFromHid(0x58) == Key::NumpadEnter);
    static_assert(KeyFromHid(0xe0) == Key::ControlLeft && KeyFromHid(0xe4) == Key::ControlRight);
    static_assert(KeyFromHid(0xe1) == Key::ShiftLeft && KeyFromHid(0xe5) == Key::ShiftRight);
    static_assert(KeyFromHid(0xe3) == Key::MetaLeft && KeyFromHid(0xe7) == Key::MetaRight);
    static_assert(KeyFromHid(0) == Key::None && KeyFromHid(0xffff) == Key::None);

    HardwareInput hw;
    Receiver app;
    CHECK(!hw.Key(app, 0xff, Phase::Begin, 0, 1));
    CHECK(!hw.Key(app, 0x1a, Phase::Change, 0, 1) && !app.calls);
    CHECK(hw.Key(app, 0xe1, Phase::Begin, input::kModShift, 2) && app.code == 160 && !app.repeat);
    CHECK(hw.Key(app, 0x1a, Phase::Begin, input::kModShift, 3) && app.down && app.code == 'W');
    CHECK(hw.Key(app, 0x1a, Phase::Change, input::kModShift, 4) && app.repeat && app.modifiers == 1u);
    hw.ReleaseKeys(app, 5);
    CHECK(app.calls == 5 && !app.down);
    CHECK(!hw.Key(app, 0x1a, Phase::End, 0, 6));
    app.full = true;
    CHECK(!hw.Key(app, 0x1a, Phase::Begin, 0, 7));
    CHECK(!hw.Key(app, 0x1a, Phase::Change, 0, 8));
    app.full = false;
    CHECK(hw.Key(app, 0xe5, Phase::Begin, 1, 9) && app.code == 161);
    app.full = true;
    CHECK(hw.Key(app, 0xe5, Phase::End, 0, 10));
    CHECK(!hw.Key(app, 0xe5, Phase::Begin, 1, 11));
    app.full = false;
    hw.Retry(app, 12);
    CHECK(app.calls == 9 && app.code == 161 && !app.down);
    hw.Retry(app, 13);
    CHECK(app.calls == 9);

    CHECK(!hw.BeginMouse(app, 0, 1, 1, 14));
    CHECK(hw.BeginMouse(app, 2, 7, 8, 15) && app.code == 257 && app.down);
    CHECK(!hw.BeginMouse(app, 1, 8, 9, 16));
    hw.EndMouse(app, false, 9, 10, 17);
    CHECK(app.code == 257 && !app.down && !app.cancel && app.x == 9 && app.y == 10);
    CHECK(hw.BeginMouse(app, 1, 7, 8, 18) && app.code == 256);
    app.full = true;
    hw.EndMouse(app, false, 10, 11, 19);
    CHECK(!hw.BeginMouse(app, 2, 12, 13, 20));
    app.full = false;
    hw.Retry(app, 21);
    CHECK(app.cancel && app.code == 256 && app.x == 10 && app.y == 11);
    CHECK(hw.BeginMouse(app, 3, 14, 15, 22));
    hw.EndMouse(app, true, 0, 0, 23);
    hw.EndMouse(app, false, 0, 0, 24);
    CHECK(app.cancel && app.calls == 18);
    using Kind = input::EventKind;
    CHECK(hw.Touch(app, 0, Kind::Down, 5, 6, 25));
    app.full = true;
    CHECK(hw.Touch(app, 0, Kind::TouchMove, 7, 8, 26));
    CHECK(!hw.Touch(app, 1, Kind::Down, 6, 7, 27) && hw.TouchAvailable(1));
    CHECK(!hw.Touch(app, 0, Kind::Up, 7, 8, 28) && !hw.TouchAvailable(0));
    hw.Retry(app, 29);
    CHECK(!hw.TouchAvailable(0) && app.lastTouch == Kind::Cancel && app.lastTouchId == 1u);
    app.full = false;
    CHECK(!hw.Touch(app, 0, Kind::Down, 5, 6, 30));
    CHECK(hw.Touch(app, 1, Kind::Down, 5, 6, 31));
    hw.Retry(app, 32);
    CHECK(hw.TouchAvailable(0) && !hw.TouchAvailable(1) && app.lastTouchId == 1u);
    CHECK(!hw.Touch(app, 1, Kind::Up, 5, 6, 33) && hw.TouchAvailable(1));
    CHECK(app.lastTouch == Kind::Up && app.lastTouchId == 2u);
    CHECK(hw.Touch(app, 9, Kind::Down, 1, 2, 34));
    app.full = true;
    CHECK(!hw.Touch(app, 9, Kind::Cancel, 0, 0, 35) && !hw.TouchAvailable(9));
    app.full = false;
    hw.Retry(app, 36);
    CHECK(hw.TouchAvailable(9) && app.lastTouchId == 10u && app.lastTouch == Kind::Cancel);
    CHECK(!hw.TouchAvailable(10) && app.calls == 29);
    return 0;
}
