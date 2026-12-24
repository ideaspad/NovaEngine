#pragma once

#include <foundation.hpp>

namespace nova::input {

inline constexpr uint32_t kKeyCodesHeaderAbiVersion = 1u;

// Modifier bitmask carried on HostEvent, PointerEvent, ActionFrame, and InputBinding.
inline constexpr uint8_t kModNone = 0u;
inline constexpr uint8_t kModShift = 1u << 0u;
inline constexpr uint8_t kModCtrl = 1u << 1u;
inline constexpr uint8_t kModAlt = 1u << 2u;
inline constexpr uint8_t kModMeta = 1u << 3u;
inline constexpr uint8_t kModCapsLock = 1u << 4u;
inline constexpr uint8_t kModNumLock = 1u << 5u;
inline constexpr uint8_t kModAll = 0x3Fu;

[[nodiscard]] constexpr bool IsValidModifierMask(uint8_t modifiers) noexcept {
    return (modifiers & static_cast<uint8_t>(~kModAll)) == 0u;
}

[[nodiscard]] constexpr uint8_t SanitizeModifierMask(uint8_t modifiers) noexcept {
    return static_cast<uint8_t>(modifiers & kModAll);
}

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

inline constexpr uint32_t kCanonicalPhysicalKeyCount = 129u;
inline constexpr uint32_t kMinMouseControlCode = ControlCode(PhysicalKey::MouseLeft);
inline constexpr uint32_t kMaxMouseControlCode = ControlCode(PhysicalKey::MouseHover);
inline constexpr uint32_t kMaxCanonicalPhysicalKeyCode = ControlCode(PhysicalKey::TouchPrimary);

[[nodiscard]] constexpr bool IsKnownPhysicalKey(uint32_t code) noexcept {
    switch (static_cast<PhysicalKey>(code)) {
        case PhysicalKey::Backspace:
        case PhysicalKey::Tab:
        case PhysicalKey::Enter:
        case PhysicalKey::Pause:
        case PhysicalKey::CapsLock:
        case PhysicalKey::Escape:
        case PhysicalKey::Space:
        case PhysicalKey::PageUp:
        case PhysicalKey::PageDown:
        case PhysicalKey::End:
        case PhysicalKey::Home:
        case PhysicalKey::ArrowLeft:
        case PhysicalKey::ArrowUp:
        case PhysicalKey::ArrowRight:
        case PhysicalKey::ArrowDown:
        case PhysicalKey::PrintScreen:
        case PhysicalKey::Insert:
        case PhysicalKey::Delete:
        case PhysicalKey::Digit0:
        case PhysicalKey::Digit1:
        case PhysicalKey::Digit2:
        case PhysicalKey::Digit3:
        case PhysicalKey::Digit4:
        case PhysicalKey::Digit5:
        case PhysicalKey::Digit6:
        case PhysicalKey::Digit7:
        case PhysicalKey::Digit8:
        case PhysicalKey::Digit9:
        case PhysicalKey::KeyA:
        case PhysicalKey::KeyB:
        case PhysicalKey::KeyC:
        case PhysicalKey::KeyD:
        case PhysicalKey::KeyE:
        case PhysicalKey::KeyF:
        case PhysicalKey::KeyG:
        case PhysicalKey::KeyH:
        case PhysicalKey::KeyI:
        case PhysicalKey::KeyJ:
        case PhysicalKey::KeyK:
        case PhysicalKey::KeyL:
        case PhysicalKey::KeyM:
        case PhysicalKey::KeyN:
        case PhysicalKey::KeyO:
        case PhysicalKey::KeyP:
        case PhysicalKey::KeyQ:
        case PhysicalKey::KeyR:
        case PhysicalKey::KeyS:
        case PhysicalKey::KeyT:
        case PhysicalKey::KeyU:
        case PhysicalKey::KeyV:
        case PhysicalKey::KeyW:
        case PhysicalKey::KeyX:
        case PhysicalKey::KeyY:
        case PhysicalKey::KeyZ:
        case PhysicalKey::Numpad0:
        case PhysicalKey::Numpad1:
        case PhysicalKey::Numpad2:
        case PhysicalKey::Numpad3:
        case PhysicalKey::Numpad4:
        case PhysicalKey::Numpad5:
        case PhysicalKey::Numpad6:
        case PhysicalKey::Numpad7:
        case PhysicalKey::Numpad8:
        case PhysicalKey::Numpad9:
        case PhysicalKey::NumpadMultiply:
        case PhysicalKey::NumpadAdd:
        case PhysicalKey::NumpadSubtract:
        case PhysicalKey::NumpadDecimal:
        case PhysicalKey::NumpadDivide:
        case PhysicalKey::F1:
        case PhysicalKey::F2:
        case PhysicalKey::F3:
        case PhysicalKey::F4:
        case PhysicalKey::F5:
        case PhysicalKey::F6:
        case PhysicalKey::F7:
        case PhysicalKey::F8:
        case PhysicalKey::F9:
        case PhysicalKey::F10:
        case PhysicalKey::F11:
        case PhysicalKey::F12:
        case PhysicalKey::F13:
        case PhysicalKey::F14:
        case PhysicalKey::F15:
        case PhysicalKey::F16:
        case PhysicalKey::F17:
        case PhysicalKey::F18:
        case PhysicalKey::F19:
        case PhysicalKey::F20:
        case PhysicalKey::F21:
        case PhysicalKey::F22:
        case PhysicalKey::F23:
        case PhysicalKey::F24:
        case PhysicalKey::NumpadEnter:
        case PhysicalKey::NumpadEqual:
        case PhysicalKey::NumpadComma:
        case PhysicalKey::NumLock:
        case PhysicalKey::ScrollLock:
        case PhysicalKey::ContextMenu:
        case PhysicalKey::ShiftLeft:
        case PhysicalKey::ShiftRight:
        case PhysicalKey::ControlLeft:
        case PhysicalKey::ControlRight:
        case PhysicalKey::AltLeft:
        case PhysicalKey::AltRight:
        case PhysicalKey::MetaLeft:
        case PhysicalKey::MetaRight:
        case PhysicalKey::Semicolon:
        case PhysicalKey::Equal:
        case PhysicalKey::Comma:
        case PhysicalKey::Minus:
        case PhysicalKey::Period:
        case PhysicalKey::Slash:
        case PhysicalKey::Backquote:
        case PhysicalKey::BracketLeft:
        case PhysicalKey::Backslash:
        case PhysicalKey::BracketRight:
        case PhysicalKey::Quote:
        case PhysicalKey::IntlBackslash:
        case PhysicalKey::IntlRo:
        case PhysicalKey::IntlYen:
        case PhysicalKey::MouseLeft:
        case PhysicalKey::MouseRight:
        case PhysicalKey::MouseMiddle:
        case PhysicalKey::MouseBack:
        case PhysicalKey::MouseForward:
        case PhysicalKey::MouseWheel:
        case PhysicalKey::MouseHover:
        case PhysicalKey::TouchPrimary:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] constexpr bool IsKnownPhysicalKey(PhysicalKey key) noexcept {
    return IsKnownPhysicalKey(ControlCode(key));
}

[[nodiscard]] constexpr bool IsMouseControlCode(uint32_t code) noexcept {
    return code >= kMinMouseControlCode && code <= kMaxMouseControlCode;
}

[[nodiscard]] constexpr bool IsKeyboardPhysicalKey(uint32_t code) noexcept {
    return code != 0u && code < kMinMouseControlCode && IsKnownPhysicalKey(code);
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

// ABI-preserving enum, bitmask, and key-range invariants.
static_assert(sizeof(PhysicalKey) == 4u && alignof(PhysicalKey) == 4u,
              "PhysicalKey must remain uint32_t-backed");
static_assert(kModNone == 0u &&
                  kModAll == (kModShift | kModCtrl | kModAlt | kModMeta | kModCapsLock | kModNumLock),
              "Modifier bitmask definitions must remain stable");
static_assert((kModShift & kModCtrl) == 0u && (kModAlt & kModMeta) == 0u &&
                  (kModCapsLock & kModNumLock) == 0u &&
                  ((kModShift | kModCtrl) & (kModAlt | kModMeta | kModCapsLock | kModNumLock)) == 0u,
              "Modifier bits must be pairwise disjoint");
static_assert(IsValidModifierMask(kModNone) && IsValidModifierMask(kModAll) &&
                  !IsValidModifierMask(static_cast<uint8_t>(kModAll + 1u)) && !IsValidModifierMask(0xFFu),
              "IsValidModifierMask must reject reserved high modifier bits");
static_assert(SanitizeModifierMask(0xFFu) == kModAll && SanitizeModifierMask(kModShift | 0x80u) == kModShift,
              "SanitizeModifierMask must mask to kModAll");
static_assert(ControlCode(PhysicalKey::None) == 0u && ControlCode(PhysicalKey::Backspace) == 8u &&
                  ControlCode(PhysicalKey::Tab) == 9u && ControlCode(PhysicalKey::Enter) == 13u &&
                  ControlCode(PhysicalKey::Escape) == 27u && ControlCode(PhysicalKey::Space) == 32u,
              "ASCII/DOM control key codes must remain ABI-stable");
static_assert(ControlCode(PhysicalKey::ArrowLeft) == 37u && ControlCode(PhysicalKey::ArrowDown) == 40u &&
                  ControlCode(PhysicalKey::Digit0) == 48u && ControlCode(PhysicalKey::Digit9) == 57u &&
                  ControlCode(PhysicalKey::KeyA) == 65u && ControlCode(PhysicalKey::KeyZ) == 90u,
              "Arrow, digit, and Latin key codes must remain ABI-stable");
static_assert(ControlCode(PhysicalKey::Numpad0) == 96u && ControlCode(PhysicalKey::Numpad9) == 105u &&
                  ControlCode(PhysicalKey::F1) == 112u && ControlCode(PhysicalKey::F24) == 135u &&
                  ControlCode(PhysicalKey::ShiftLeft) == 160u && ControlCode(PhysicalKey::MetaRight) == 167u,
              "Numpad, function, and modifier key codes must remain ABI-stable");
static_assert(kMinMouseControlCode == 256u && kMaxMouseControlCode == 262u &&
                  kMaxCanonicalPhysicalKeyCode == 272u,
              "Mouse and touch control code ranges must remain ABI-stable");
static_assert(!IsKnownPhysicalKey(PhysicalKey::None) && !IsKnownPhysicalKey(108u) && !IsKnownPhysicalKey(255u) &&
                  !IsKnownPhysicalKey(263u) && !IsKnownPhysicalKey(UINT32_MAX),
              "Unassigned physical key gaps must be rejected");
static_assert(IsKeyboardPhysicalKey(ControlCode(PhysicalKey::KeyA)) &&
                  IsKeyboardPhysicalKey(ControlCode(PhysicalKey::IntlYen)) &&
                  !IsKeyboardPhysicalKey(ControlCode(PhysicalKey::MouseLeft)) &&
                  !IsKeyboardPhysicalKey(ControlCode(PhysicalKey::TouchPrimary)),
              "Keyboard physical key range must exclude mouse and touch codes");
static_assert(IsMouseControlCode(ControlCode(PhysicalKey::MouseLeft)) &&
                  IsMouseControlCode(ControlCode(PhysicalKey::MouseHover)) &&
                  !IsMouseControlCode(ControlCode(PhysicalKey::IntlYen)) &&
                  !IsMouseControlCode(ControlCode(PhysicalKey::TouchPrimary)),
              "Mouse control range must cover 256..262 exclusively");
static_assert(IsModifierCode(ControlCode(PhysicalKey::ShiftLeft)) &&
                  IsModifierCode(ControlCode(PhysicalKey::NumLock)) &&
                  ModifierBitForCode(ControlCode(PhysicalKey::AltRight)) == kModAlt &&
                  !IsModifierCode(ControlCode(PhysicalKey::Space)) &&
                  !IsModifierCode(ControlCode(PhysicalKey::None)),
              "Modifier key mapping must remain accurate");

} // namespace nova::input
