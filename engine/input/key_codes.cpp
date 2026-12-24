#include "key_codes.hpp"

namespace nova::input {
namespace {

struct KeyNameEntry {
    PhysicalKey key;
    const char* name;
    size_t length;
};

#define NOVA_KEY_ENTRY(K) {PhysicalKey::K, #K, sizeof(#K) - 1u}

constexpr KeyNameEntry kKeyTable[] = {
    NOVA_KEY_ENTRY(Backspace),      NOVA_KEY_ENTRY(Tab),           NOVA_KEY_ENTRY(Enter),
    NOVA_KEY_ENTRY(Pause),          NOVA_KEY_ENTRY(CapsLock),      NOVA_KEY_ENTRY(Escape),
    NOVA_KEY_ENTRY(Space),          NOVA_KEY_ENTRY(PageUp),        NOVA_KEY_ENTRY(PageDown),
    NOVA_KEY_ENTRY(End),            NOVA_KEY_ENTRY(Home),          NOVA_KEY_ENTRY(ArrowLeft),
    NOVA_KEY_ENTRY(ArrowUp),        NOVA_KEY_ENTRY(ArrowRight),    NOVA_KEY_ENTRY(ArrowDown),
    NOVA_KEY_ENTRY(PrintScreen),    NOVA_KEY_ENTRY(Insert),        NOVA_KEY_ENTRY(Delete),
    NOVA_KEY_ENTRY(Digit0),         NOVA_KEY_ENTRY(Digit1),        NOVA_KEY_ENTRY(Digit2),
    NOVA_KEY_ENTRY(Digit3),         NOVA_KEY_ENTRY(Digit4),        NOVA_KEY_ENTRY(Digit5),
    NOVA_KEY_ENTRY(Digit6),         NOVA_KEY_ENTRY(Digit7),        NOVA_KEY_ENTRY(Digit8),
    NOVA_KEY_ENTRY(Digit9),         NOVA_KEY_ENTRY(KeyA),          NOVA_KEY_ENTRY(KeyB),
    NOVA_KEY_ENTRY(KeyC),           NOVA_KEY_ENTRY(KeyD),          NOVA_KEY_ENTRY(KeyE),
    NOVA_KEY_ENTRY(KeyF),           NOVA_KEY_ENTRY(KeyG),          NOVA_KEY_ENTRY(KeyH),
    NOVA_KEY_ENTRY(KeyI),           NOVA_KEY_ENTRY(KeyJ),          NOVA_KEY_ENTRY(KeyK),
    NOVA_KEY_ENTRY(KeyL),           NOVA_KEY_ENTRY(KeyM),          NOVA_KEY_ENTRY(KeyN),
    NOVA_KEY_ENTRY(KeyO),           NOVA_KEY_ENTRY(KeyP),          NOVA_KEY_ENTRY(KeyQ),
    NOVA_KEY_ENTRY(KeyR),           NOVA_KEY_ENTRY(KeyS),          NOVA_KEY_ENTRY(KeyT),
    NOVA_KEY_ENTRY(KeyU),           NOVA_KEY_ENTRY(KeyV),          NOVA_KEY_ENTRY(KeyW),
    NOVA_KEY_ENTRY(KeyX),           NOVA_KEY_ENTRY(KeyY),          NOVA_KEY_ENTRY(KeyZ),
    NOVA_KEY_ENTRY(Numpad0),        NOVA_KEY_ENTRY(Numpad1),       NOVA_KEY_ENTRY(Numpad2),
    NOVA_KEY_ENTRY(Numpad3),        NOVA_KEY_ENTRY(Numpad4),       NOVA_KEY_ENTRY(Numpad5),
    NOVA_KEY_ENTRY(Numpad6),        NOVA_KEY_ENTRY(Numpad7),       NOVA_KEY_ENTRY(Numpad8),
    NOVA_KEY_ENTRY(Numpad9),        NOVA_KEY_ENTRY(NumpadMultiply), NOVA_KEY_ENTRY(NumpadAdd),
    NOVA_KEY_ENTRY(NumpadSubtract), NOVA_KEY_ENTRY(NumpadDecimal), NOVA_KEY_ENTRY(NumpadDivide),
    NOVA_KEY_ENTRY(F1),             NOVA_KEY_ENTRY(F2),            NOVA_KEY_ENTRY(F3),
    NOVA_KEY_ENTRY(F4),             NOVA_KEY_ENTRY(F5),            NOVA_KEY_ENTRY(F6),
    NOVA_KEY_ENTRY(F7),             NOVA_KEY_ENTRY(F8),            NOVA_KEY_ENTRY(F9),
    NOVA_KEY_ENTRY(F10),            NOVA_KEY_ENTRY(F11),           NOVA_KEY_ENTRY(F12),
    NOVA_KEY_ENTRY(F13),            NOVA_KEY_ENTRY(F14),           NOVA_KEY_ENTRY(F15),
    NOVA_KEY_ENTRY(F16),            NOVA_KEY_ENTRY(F17),           NOVA_KEY_ENTRY(F18),
    NOVA_KEY_ENTRY(F19),            NOVA_KEY_ENTRY(F20),           NOVA_KEY_ENTRY(F21),
    NOVA_KEY_ENTRY(F22),            NOVA_KEY_ENTRY(F23),           NOVA_KEY_ENTRY(F24),
    NOVA_KEY_ENTRY(NumpadEnter),    NOVA_KEY_ENTRY(NumpadEqual),   NOVA_KEY_ENTRY(NumpadComma),
    NOVA_KEY_ENTRY(NumLock),        NOVA_KEY_ENTRY(ScrollLock),    NOVA_KEY_ENTRY(ContextMenu),
    NOVA_KEY_ENTRY(ShiftLeft),      NOVA_KEY_ENTRY(ShiftRight),    NOVA_KEY_ENTRY(ControlLeft),
    NOVA_KEY_ENTRY(ControlRight),   NOVA_KEY_ENTRY(AltLeft),       NOVA_KEY_ENTRY(AltRight),
    NOVA_KEY_ENTRY(MetaLeft),       NOVA_KEY_ENTRY(MetaRight),     NOVA_KEY_ENTRY(Semicolon),
    NOVA_KEY_ENTRY(Equal),          NOVA_KEY_ENTRY(Comma),         NOVA_KEY_ENTRY(Minus),
    NOVA_KEY_ENTRY(Period),         NOVA_KEY_ENTRY(Slash),         NOVA_KEY_ENTRY(Backquote),
    NOVA_KEY_ENTRY(BracketLeft),    NOVA_KEY_ENTRY(Backslash),     NOVA_KEY_ENTRY(BracketRight),
    NOVA_KEY_ENTRY(Quote),          NOVA_KEY_ENTRY(IntlBackslash), NOVA_KEY_ENTRY(IntlRo),
    NOVA_KEY_ENTRY(IntlYen),        NOVA_KEY_ENTRY(MouseLeft),     NOVA_KEY_ENTRY(MouseRight),
    NOVA_KEY_ENTRY(MouseMiddle),    NOVA_KEY_ENTRY(MouseBack),     NOVA_KEY_ENTRY(MouseForward),
    NOVA_KEY_ENTRY(MouseWheel),     NOVA_KEY_ENTRY(MouseHover),    NOVA_KEY_ENTRY(TouchPrimary),
};

#undef NOVA_KEY_ENTRY

constexpr size_t kKeyTableCount = sizeof(kKeyTable) / sizeof(kKeyTable[0]);

constexpr bool BytesEqual(const char* a, const char* b, size_t len) noexcept {
    for (size_t i = 0; i < len; ++i) {
        if (a[i] != b[i]) {
            return false;
        }
    }
    return true;
}

constexpr bool ValidateKeyTable() noexcept {
    for (size_t i = 0; i < kKeyTableCount; ++i) {
        if (kKeyTable[i].key == PhysicalKey::None || kKeyTable[i].name == nullptr || kKeyTable[i].length == 0u) {
            return false;
        }
        if (i > 0u && ControlCode(kKeyTable[i - 1u].key) >= ControlCode(kKeyTable[i].key)) {
            return false;
        }
        for (size_t j = 0; j < i; ++j) {
            if (kKeyTable[j].length == kKeyTable[i].length &&
                BytesEqual(kKeyTable[j].name, kKeyTable[i].name, kKeyTable[i].length)) {
                return false;
            }
        }
    }
    return true;
}

constexpr size_t MinKeyNameLength() noexcept {
    size_t minLen = kKeyTable[0].length;
    for (size_t i = 1; i < kKeyTableCount; ++i) {
        if (kKeyTable[i].length < minLen) {
            minLen = kKeyTable[i].length;
        }
    }
    return minLen;
}

constexpr size_t MaxKeyNameLength() noexcept {
    size_t maxLen = kKeyTable[0].length;
    for (size_t i = 1; i < kKeyTableCount; ++i) {
        if (kKeyTable[i].length > maxLen) {
            maxLen = kKeyTable[i].length;
        }
    }
    return maxLen;
}

static_assert(ValidateKeyTable(), "kKeyTable must have strictly ascending unique keys and unique non-empty names");
constexpr size_t kMinKeyNameLength = MinKeyNameLength();
constexpr size_t kMaxKeyNameLength = MaxKeyNameLength();

} // namespace

PhysicalKey PhysicalKeyFromW3cCode(StringView code) noexcept {
    const size_t len = code.Size();
    if (code.Data() == nullptr || len < kMinKeyNameLength || len > kMaxKeyNameLength) {
        return PhysicalKey::None;
    }
    for (const auto& entry : kKeyTable) {
        if (entry.length == len && StringView(entry.name, entry.length) == code) {
            return entry.key;
        }
    }
    return PhysicalKey::None;
}

StringView W3cCodeFromPhysicalKey(PhysicalKey key) noexcept {
    const uint32_t target = ControlCode(key);
    if (target == 0u) {
        return {};
    }
    size_t lo = 0;
    size_t hi = kKeyTableCount;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2u;
        const uint32_t midCode = ControlCode(kKeyTable[mid].key);
        if (midCode == target) {
            return StringView(kKeyTable[mid].name, kKeyTable[mid].length);
        }
        if (midCode < target) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return {};
}

uint32_t ControlCodeFromW3cCode(StringView code) noexcept {
    return ControlCode(PhysicalKeyFromW3cCode(code));
}

} // namespace nova::input
