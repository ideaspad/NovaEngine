#pragma once

#include "raw_events.hpp"

namespace nova::ios_host {

// UIKit UIKey.keyCode uses the USB HID Keyboard/Keypad page, not characters.
[[nodiscard]] constexpr input::PhysicalKey KeyFromHid(uint32_t usage) noexcept {
    using K = input::PhysicalKey;
    if (usage >= 0x04 && usage <= 0x1d) return static_cast<K>(input::ControlCode(K::KeyA) + usage - 0x04);
    if (usage >= 0x1e && usage <= 0x26) return static_cast<K>(input::ControlCode(K::Digit1) + usage - 0x1e);
    if (usage >= 0x3a && usage <= 0x45) return static_cast<K>(input::ControlCode(K::F1) + usage - 0x3a);
    if (usage >= 0x59 && usage <= 0x61) return static_cast<K>(input::ControlCode(K::Numpad1) + usage - 0x59);
    if (usage >= 0x68 && usage <= 0x73) return static_cast<K>(input::ControlCode(K::F13) + usage - 0x68);
    switch (usage) {
        case 0x27: return K::Digit0;
        case 0x28: return K::Enter;
        case 0x29: return K::Escape;
        case 0x2a: return K::Backspace;
        case 0x2b: return K::Tab;
        case 0x2c: return K::Space;
        case 0x2d: return K::Minus;
        case 0x2e: return K::Equal;
        case 0x2f: return K::BracketLeft;
        case 0x30: return K::BracketRight;
        case 0x31:
        case 0x32: return K::Backslash;
        case 0x33: return K::Semicolon;
        case 0x34: return K::Quote;
        case 0x35: return K::Backquote;
        case 0x36: return K::Comma;
        case 0x37: return K::Period;
        case 0x38: return K::Slash;
        case 0x39: return K::CapsLock;
        case 0x46: return K::PrintScreen;
        case 0x47: return K::ScrollLock;
        case 0x48: return K::Pause;
        case 0x49: return K::Insert;
        case 0x4a: return K::Home;
        case 0x4b: return K::PageUp;
        case 0x4c: return K::Delete;
        case 0x4d: return K::End;
        case 0x4e: return K::PageDown;
        case 0x4f: return K::ArrowRight;
        case 0x50: return K::ArrowLeft;
        case 0x51: return K::ArrowDown;
        case 0x52: return K::ArrowUp;
        case 0x53: return K::NumLock;
        case 0x54: return K::NumpadDivide;
        case 0x55: return K::NumpadMultiply;
        case 0x56: return K::NumpadSubtract;
        case 0x57: return K::NumpadAdd;
        case 0x58: return K::NumpadEnter;
        case 0x62: return K::Numpad0;
        case 0x63: return K::NumpadDecimal;
        case 0x64: return K::IntlBackslash;
        case 0x65: return K::ContextMenu;
        case 0x67: return K::NumpadEqual;
        case 0x85: return K::NumpadComma;
        case 0x87: return K::IntlRo;
        case 0x89: return K::IntlYen;
        case 0xe0: return K::ControlLeft;
        case 0xe1: return K::ShiftLeft;
        case 0xe2: return K::AltLeft;
        case 0xe3: return K::MetaLeft;
        case 0xe4: return K::ControlRight;
        case 0xe5: return K::ShiftRight;
        case 0xe6: return K::AltRight;
        case 0xe7: return K::MetaRight;
        default: return K::None;
    }
}

// Do not synthesize another down when the original press was rejected.
// A failed release retains ownership until the next frame or a PAL barrier.
class HardwareInput {
public:
    enum class Phase { Begin, Change, End };

    template<class App>
    bool Key(App& app, uint32_t usage, Phase phase, uint32_t modifiers, uint64_t us) noexcept {
        const uint32_t code = input::ControlCode(KeyFromHid(usage));
        if (!code || code >= 256u) return false;
        if (phase == Phase::End) {
            if (!m_held[code]) return false;
            Release(app, code, modifiers, us);
            return true;
        }
        if (m_pending[code] || (!m_held[code] && phase == Phase::Change)) return false;
        if (!app.FeedKeyWithModifiers(code, true, m_held[code], modifiers, us)) return false;
        m_held[code] = true;
        return true;
    }

    template<class App>
    void ReleaseKeys(App& app, uint64_t us) noexcept {
        for (uint32_t i = 1; i < 256u; ++i) {
            if (m_held[i]) Release(app, i, 0, us);
        }
    }

    template<class App>
    void Retry(App& app, uint64_t us) noexcept {
        if (m_retryKeys) {
            m_retryKeys = false;
            for (uint32_t i = 1; i < 256u; ++i) {
                if (m_pending[i]) Release(app, i, 0, us);
            }
        }
        if (m_retryMouse) EndMouse(app, true, m_x, m_y, us);
        for (uint32_t i = 0; i < kTouchSlots; ++i) {
            if (m_pendingCancel[i] && app.FeedTouch(input::EventKind::Cancel, 0, 0, i + 1u, us)) {
                m_pendingCancel[i] = false;
            }
        }
    }

    // A rejected move preserves the original owner. A rejected up is retired
    // as a cancel so a later retry cannot activate a different UI target.
    static constexpr uint32_t kTouchSlots = 10;

    [[nodiscard]] bool TouchAvailable(uint32_t slot) const noexcept {
        return slot < kTouchSlots && !m_active[slot] && !m_pendingCancel[slot];
    }

    template<class App>
    bool Touch(App& app, uint32_t slot, input::EventKind kind, float x, float y, uint64_t us) noexcept {
        using Kind = input::EventKind;
        if (slot >= kTouchSlots) return false;
        if (kind == Kind::Down) {
            if (!TouchAvailable(slot)) return false;
            m_active[slot] = static_cast<bool>(app.FeedTouch(kind, x, y, slot + 1u, us));
        } else if (m_active[slot]) {
            const auto result = app.FeedTouch(kind, x, y, slot + 1u, us);
            if (kind == Kind::Cancel || kind == Kind::Up) {
                m_active[slot] = false;
                m_pendingCancel[slot] = !result;
            }
        }
        return m_active[slot];
    }

    // iPadOS delivers a single indirect pointer stream. Remember the original
    // buttons, since touchesEnded may already report an empty button mask.
    template<class App>
    bool BeginMouse(App& app, uint32_t mask, float x, float y, uint64_t us) noexcept {
        if (m_buttons) return false;
        for (uint32_t i = 0; i < 5u; ++i) {
            if ((mask & (1u << i)) && app.FeedPointerButton(Button(i), true, x, y, 1u, us)) {
                m_buttons |= 1u << i;
            }
        }
        return m_buttons != 0u;
    }

    template<class App>
    void EndMouse(App& app, bool cancel, float x, float y, uint64_t us) noexcept {
        for (uint32_t i = 0; i < 5u; ++i) {
            if (!(m_buttons & (1u << i))) continue;
            const auto sent = cancel ? app.FeedPointerCancel(1u, x, y, us, false, Button(i))
                                     : app.FeedPointerButton(Button(i), false, x, y, 1u, us);
            if (sent) m_buttons &= ~(1u << i);
        }
        m_retryMouse = m_buttons != 0u;
        m_x = x;
        m_y = y;
    }

private:
    static constexpr uint32_t Button(uint32_t i) noexcept {
        return input::ControlCode(input::PhysicalKey::MouseLeft) + i;
    }

    template<class App>
    void Release(App& app, uint32_t code, uint32_t modifiers, uint64_t us) noexcept {
        const bool retry = !app.FeedKeyWithModifiers(code, false, false, modifiers, us);
        m_held[code] = m_pending[code] = retry;
        m_retryKeys |= retry;
    }

    bool m_active[kTouchSlots]{};
    bool m_pendingCancel[kTouchSlots]{};
    bool m_held[256]{};
    bool m_pending[256]{};
    bool m_retryKeys = false;
    bool m_retryMouse = false;
    uint32_t m_buttons = 0;
    float m_x = 0, m_y = 0;
};

} // namespace nova::ios_host
