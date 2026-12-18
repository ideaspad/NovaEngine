#pragma once

#include <foundation.hpp>

namespace nova::input {

// Modifier bitmask carried on HostEvent, PointerEvent, ActionFrame, and InputBinding.
inline constexpr uint8_t kModNone = 0u;
inline constexpr uint8_t kModShift = 1u << 0u;
inline constexpr uint8_t kModCtrl = 1u << 1u;
inline constexpr uint8_t kModAlt = 1u << 2u;
inline constexpr uint8_t kModMeta = 1u << 3u;
inline constexpr uint8_t kModCapsLock = 1u << 4u;
inline constexpr uint8_t kModNumLock = 1u << 5u;
inline constexpr uint8_t kModAll = 0x3Fu;

// Complete W3C UI Events physical key codes (KeyboardEvent.code) plus canonical mouse/touch
// control codes. Values in 0..255 preserve legacy ASCII/DOM numeric compatibility (Enter=13,
// Escape=27, Space=32, Arrows=37..40, Digit0..9=48..57, KeyA..Z=65..90).
enum class PhysicalKey : uint32_t {
    None = 0u,

    // Control & whitespace
    Backspace = 8u,
    Tab = 9u,
    Enter = 13u,
    Pause = 19u,
    CapsLock = 20u,
    Escape = 27u,
    Space = 32u,

    // Navigation & editing
    PageUp = 33u,
    PageDown = 34u,
    End = 35u,
    Home = 36u,
    ArrowLeft = 37u,
    ArrowUp = 38u,
    ArrowRight = 39u,
    ArrowDown = 40u,
    PrintScreen = 44u,
    Insert = 45u,
    Delete = 46u,

    // Top-row digits
    Digit0 = 48u,
    Digit1 = 49u,
    Digit2 = 50u,
    Digit3 = 51u,
    Digit4 = 52u,
    Digit5 = 53u,
    Digit6 = 54u,
    Digit7 = 55u,
    Digit8 = 56u,
    Digit9 = 57u,

    // Latin letters (physical US-ANSI positions per W3C KeyboardEvent.code)
    KeyA = 65u,
    KeyB = 66u,
    KeyC = 67u,
    KeyD = 68u,
    KeyE = 69u,
    KeyF = 70u,
    KeyG = 71u,
    KeyH = 72u,
    KeyI = 73u,
    KeyJ = 74u,
    KeyK = 75u,
    KeyL = 76u,
    KeyM = 77u,
    KeyN = 78u,
    KeyO = 79u,
    KeyP = 80u,
    KeyQ = 81u,
    KeyR = 82u,
    KeyS = 83u,
    KeyT = 84u,
    KeyU = 85u,
    KeyV = 86u,
    KeyW = 87u,
    KeyX = 88u,
    KeyY = 89u,
    KeyZ = 90u,

    // Numpad
    Numpad0 = 96u,
    Numpad1 = 97u,
    Numpad2 = 98u,
    Numpad3 = 99u,
    Numpad4 = 100u,
    Numpad5 = 101u,
    Numpad6 = 102u,
    Numpad7 = 103u,
    Numpad8 = 104u,
    Numpad9 = 105u,
    NumpadMultiply = 106u,
    NumpadAdd = 107u,
    NumpadSubtract = 109u,
    NumpadDecimal = 110u,
    NumpadDivide = 111u,

    // Function keys
    F1 = 112u,
    F2 = 113u,
    F3 = 114u,
    F4 = 115u,
    F5 = 116u,
    F6 = 117u,
    F7 = 118u,
    F8 = 119u,
    F9 = 120u,
    F10 = 121u,
    F11 = 122u,
    F12 = 123u,
    F13 = 124u,
    F14 = 125u,
    F15 = 126u,
    F16 = 127u,
    F17 = 128u,
    F18 = 129u,
    F19 = 130u,
    F20 = 131u,
    F21 = 132u,
    F22 = 133u,
    F23 = 134u,
    F24 = 135u,

    // Extended numpad keys
    NumpadEnter = 136u,
    NumpadEqual = 137u,
    NumpadComma = 138u,

    // Locks & system
    NumLock = 144u,
    ScrollLock = 145u,
    ContextMenu = 146u,

    // Left / right physical modifiers
    ShiftLeft = 160u,
    ShiftRight = 161u,
    ControlLeft = 162u,
    ControlRight = 163u,
    AltLeft = 164u,
    AltRight = 165u,
    MetaLeft = 166u,
    MetaRight = 167u,

    // Punctuation & international keys
    Semicolon = 186u,
    Equal = 187u,
    Comma = 188u,
    Minus = 189u,
    Period = 190u,
    Slash = 191u,
    Backquote = 192u,
    BracketLeft = 219u,
    Backslash = 220u,
    BracketRight = 221u,
    Quote = 222u,
    IntlBackslash = 226u,
    IntlRo = 227u,
    IntlYen = 228u,

    // Mouse buttons & controls
    MouseLeft = 256u,
    MouseRight = 257u,
    MouseMiddle = 258u,
    MouseBack = 259u,
    MouseForward = 260u,
    MouseWheel = 261u,
    MouseHover = 262u,

    // Touch controls
    TouchPrimary = 272u,
};

[[nodiscard]] constexpr uint32_t ControlCode(PhysicalKey key) noexcept {
    return static_cast<uint32_t>(key);
}

[[nodiscard]] constexpr uint8_t ModifierBitForCode(uint32_t code) noexcept {
    switch (static_cast<PhysicalKey>(code)) {
        case PhysicalKey::ShiftLeft:
        case PhysicalKey::ShiftRight:
            return kModShift;
        case PhysicalKey::ControlLeft:
        case PhysicalKey::ControlRight:
            return kModCtrl;
        case PhysicalKey::AltLeft:
        case PhysicalKey::AltRight:
            return kModAlt;
        case PhysicalKey::MetaLeft:
        case PhysicalKey::MetaRight:
            return kModMeta;
        case PhysicalKey::CapsLock:
            return kModCapsLock;
        case PhysicalKey::NumLock:
            return kModNumLock;
        default:
            return kModNone;
    }
}

[[nodiscard]] constexpr bool IsModifierCode(uint32_t code) noexcept {
    return ModifierBitForCode(code) != kModNone;
}

// Translates a W3C KeyboardEvent.code string (or canonical mouse/touch name such as
// "MouseLeft", "MouseWheel", "TouchPrimary") to its PhysicalKey. Returns PhysicalKey::None if unknown.
[[nodiscard]] PhysicalKey PhysicalKeyFromW3cCode(StringView code) noexcept;

// Translates a PhysicalKey back to its canonical W3C KeyboardEvent.code string (empty if unknown).
[[nodiscard]] StringView W3cCodeFromPhysicalKey(PhysicalKey key) noexcept;

// Convenience helper returning the uint32_t control code (0 if unknown).
[[nodiscard]] uint32_t ControlCodeFromW3cCode(StringView code) noexcept;

} // namespace nova::input
