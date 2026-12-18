// WEB-02 / PAL §4.1.1 / WP-05: safe linear WASM memory view helper, W3C physical
// key/modifier tables, suspend-reason bitmasks, and lossless 64-bit host timestamp
// splitting for the Nova standalone browser shell.
//
// Invariants:
// - A HEAPU8 view is always re-fetched from the live Emscripten module before use;
//   no HEAP subarray, borrowed offset or pointer is retained across async work,
//   memory growth or re-entrant JS/WASM callbacks.
// - No JS FBO monkey-patching, no per-frame glGetError(), no KeyP hijack.
(function (root, factory) {
  if (typeof module === 'object' && module.exports) {
    module.exports = factory();
  } else {
    root.NovaWebBridge = factory();
  }
})(typeof globalThis !== 'undefined' ? globalThis : this, function () {
  'use strict';

  // Exact 1:1 match with engine/input/key_codes.hpp (nova::input::kMod*).
  const MODIFIER_BITS = Object.freeze({
    NONE: 0,
    SHIFT: 1 << 0,
    CTRL: 1 << 1,
    ALT: 1 << 2,
    META: 1 << 3,
    CAPS_LOCK: 1 << 4,
    NUM_LOCK: 1 << 5,
    ALL: 0x3f,
  });

  // Exact 1:1 match with engine/platform/core/host.hpp (nova::pal::SuspendReason).
  const SUSPEND_REASON = Object.freeze({
    NONE: 0,
    BLUR: 1 << 0,
    HIDDEN: 1 << 1,
    PAGE_SUSPEND: 1 << 2,
    HOST_SUSPEND: 1 << 3,
    DEVICE_LOST: 1 << 4,
    SURFACE_LOST: 1 << 5,
  });

  // Exact 1:1 match with engine/input/key_codes.hpp (nova::input::PhysicalKey).
  // KeyP (80) is a regular physical key with zero host-side pause hijacking.
  const W3C_KEY_MAP = Object.freeze({
    // Control & whitespace
    Backspace: 8,
    Tab: 9,
    Enter: 13,
    Pause: 19,
    CapsLock: 20,
    Escape: 27,
    Space: 32,

    // Navigation & editing
    PageUp: 33,
    PageDown: 34,
    End: 35,
    Home: 36,
    ArrowLeft: 37,
    ArrowUp: 38,
    ArrowRight: 39,
    ArrowDown: 40,
    PrintScreen: 44,
    Insert: 45,
    Delete: 46,

    // Top-row digits
    Digit0: 48,
    Digit1: 49,
    Digit2: 50,
    Digit3: 51,
    Digit4: 52,
    Digit5: 53,
    Digit6: 54,
    Digit7: 55,
    Digit8: 56,
    Digit9: 57,

    // Latin letters
    KeyA: 65,
    KeyB: 66,
    KeyC: 67,
    KeyD: 68,
    KeyE: 69,
    KeyF: 70,
    KeyG: 71,
    KeyH: 72,
    KeyI: 73,
    KeyJ: 74,
    KeyK: 75,
    KeyL: 76,
    KeyM: 77,
    KeyN: 78,
    KeyO: 79,
    KeyP: 80,
    KeyQ: 81,
    KeyR: 82,
    KeyS: 83,
    KeyT: 84,
    KeyU: 85,
    KeyV: 86,
    KeyW: 87,
    KeyX: 88,
    KeyY: 89,
    KeyZ: 90,

    // Numpad
    Numpad0: 96,
    Numpad1: 97,
    Numpad2: 98,
    Numpad3: 99,
    Numpad4: 100,
    Numpad5: 101,
    Numpad6: 102,
    Numpad7: 103,
    Numpad8: 104,
    Numpad9: 105,
    NumpadMultiply: 106,
    NumpadAdd: 107,
    NumpadSubtract: 109,
    NumpadDecimal: 110,
    NumpadDivide: 111,

    // Function keys
    F1: 112,
    F2: 113,
    F3: 114,
    F4: 115,
    F5: 116,
    F6: 117,
    F7: 118,
    F8: 119,
    F9: 120,
    F10: 121,
    F11: 122,
    F12: 123,
    F13: 124,
    F14: 125,
    F15: 126,
    F16: 127,
    F17: 128,
    F18: 129,
    F19: 130,
    F20: 131,
    F21: 132,
    F22: 133,
    F23: 134,
    F24: 135,

    // Extended numpad
    NumpadEnter: 136,
    NumpadEqual: 137,
    NumpadComma: 138,

    // Locks & system
    NumLock: 144,
    ScrollLock: 145,
    ContextMenu: 146,

    // Left / right physical modifiers
    ShiftLeft: 160,
    ShiftRight: 161,
    ControlLeft: 162,
    ControlRight: 163,
    AltLeft: 164,
    AltRight: 165,
    MetaLeft: 166,
    MetaRight: 167,

    // Punctuation & international
    Semicolon: 186,
    Equal: 187,
    Comma: 188,
    Minus: 189,
    Period: 190,
    Slash: 191,
    Backquote: 192,
    BracketLeft: 219,
    Backslash: 220,
    BracketRight: 221,
    Quote: 222,
    IntlBackslash: 226,
    IntlRo: 227,
    IntlYen: 228,

    // Canonical mouse & touch control codes
    MouseLeft: 256,
    MouseRight: 257,
    MouseMiddle: 258,
    MouseBack: 259,
    MouseForward: 260,
    MouseWheel: 261,
    MouseHover: 262,
    TouchPrimary: 272,
  });

  function resolveW3cKeyCode(code) {
    if (typeof code !== 'string' || code.length === 0) {
      return 0;
    }
    return Object.prototype.hasOwnProperty.call(W3C_KEY_MAP, code) ? W3C_KEY_MAP[code] : 0;
  }

  function resolveModifiers(ev) {
    if (!ev || typeof ev !== 'object') {
      return MODIFIER_BITS.NONE;
    }
    let bits = MODIFIER_BITS.NONE;
    if (ev.shiftKey) bits |= MODIFIER_BITS.SHIFT;
    if (ev.ctrlKey) bits |= MODIFIER_BITS.CTRL;
    if (ev.altKey) bits |= MODIFIER_BITS.ALT;
    if (ev.metaKey) bits |= MODIFIER_BITS.META;
    if (typeof ev.getModifierState === 'function') {
      if (ev.getModifierState('CapsLock')) bits |= MODIFIER_BITS.CAPS_LOCK;
      if (ev.getModifierState('NumLock')) bits |= MODIFIER_BITS.NUM_LOCK;
    }
    return bits & MODIFIER_BITS.ALL;
  }

  function resolvePointerButtonCode(button) {
    switch (button) {
      case 0:
        return W3C_KEY_MAP.MouseLeft;
      case 1:
        return W3C_KEY_MAP.MouseMiddle;
      case 2:
        return W3C_KEY_MAP.MouseRight;
      case 3:
        return W3C_KEY_MAP.MouseBack;
      case 4:
        return W3C_KEY_MAP.MouseForward;
      default:
        return 0;
    }
  }

  // Lossless 64-bit unsigned microsecond split matching nova::input::ComposeHostUs.
  function splitHostTimestampUs(rawUs) {
    if (typeof rawUs === 'bigint') {
      const clamped = rawUs < 0n ? 0n : rawUs;
      return {
        hi: Number((clamped >> 32n) & 0xffffffffn) >>> 0,
        lo: Number(clamped & 0xffffffffn) >>> 0,
      };
    }
    const us =
      Number.isFinite(rawUs) && rawUs >= 0
        ? Math.floor(rawUs)
        : Math.floor((globalThis.performance ? globalThis.performance.now() : Date.now()) * 1000);
    return {
      hi: Math.floor(us / 4294967296) >>> 0,
      lo: us >>> 0,
    };
  }

  function fnv1a32(bytes) {
    let hash = 2166136261 >>> 0;
    for (let i = 0; i < bytes.length; ++i) {
      hash ^= bytes[i];
      hash = Math.imul(hash, 16777619) >>> 0;
    }
    return hash >>> 0;
  }

  function patternBytes(length, seed) {
    const out = new Uint8Array(length);
    for (let i = 0; i < length; ++i) {
      out[i] = (Math.imul(i + 1, seed) + 11) & 0xff;
    }
    return out;
  }

  class LinearMemoryView {
    constructor(module) {
      this.module = module;
      this._view = null;
      this.refreshes = 0;
      this.detachedSeen = 0;
    }
    get cached() {
      return this._view;
    }
    refresh() {
      const view = this.module && this.module.HEAPU8 ? this.module.HEAPU8 : null;
      if (!view) {
        throw new Error('Emscripten HEAPU8 is unavailable');
      }
      this._view = view;
      ++this.refreshes;
      return view;
    }
    observeCached() {
      if (this._view && this._view.byteLength === 0) {
        ++this.detachedSeen;
      }
      return this._view ? this._view.byteLength : -1;
    }
    validateRange(view, offset, length) {
      if (
        !Number.isSafeInteger(offset) ||
        !Number.isSafeInteger(length) ||
        offset < 0 ||
        length < 0 ||
        offset > view.byteLength ||
        length > view.byteLength - offset
      ) {
        throw new RangeError('linear memory range out of bounds');
      }
    }
    write(offset, bytes) {
      const src =
        bytes instanceof Uint8Array
          ? bytes
          : ArrayBuffer.isView(bytes)
            ? new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength)
            : null;
      if (!src) {
        throw new TypeError('bytes must be a Uint8Array or ArrayBufferView');
      }
      const view = this.refresh();
      this.validateRange(view, offset, src.byteLength);
      view.set(src, offset);
      return view.byteLength;
    }
    read(offset, length) {
      const view = this.refresh();
      this.validateRange(view, offset, length);
      return view.slice(offset, offset + length);
    }
    // PAL §4.1.1 synchronous copy-and-commit protocol: fetches live HEAPU8 after
    // staging allocation, checks offset & capacity bounds, copies without await or
    // WASM re-entry, commits once, and guarantees release on failure.
    writeWithTicket(ticket, bytes, getOffset, getCapacity, commit, release) {
      const src =
        bytes instanceof Uint8Array
          ? bytes
          : ArrayBuffer.isView(bytes)
            ? new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength)
            : null;
      if (!src) {
        if (typeof release === 'function') release(ticket);
        throw new TypeError('bytes must be a Uint8Array or ArrayBufferView');
      }
      let rc;
      try {
        const offset = getOffset(ticket);
        const capacity = getCapacity(ticket);
        if (!Number.isSafeInteger(capacity) || capacity > 0xffffffff || src.byteLength > capacity) {
          throw new RangeError('payload exceeds ticket staging capacity');
        }
        const view = this.refresh();
        this.validateRange(view, offset, src.byteLength);
        view.set(src, offset);
        rc = commit(ticket, src.byteLength);
      } catch (err) {
        if (typeof release === 'function') {
          try {
            release(ticket);
          } catch (_) {
            // Release failure must not mask the original bridge error.
          }
        }
        throw err;
      }
      // If release itself throws, do not retry it from the commit failure path.
      if (rc !== 0 && typeof release === 'function') release(ticket);
      return rc;
    }
  }

  return {
    LinearMemoryView,
    MODIFIER_BITS,
    SUSPEND_REASON,
    W3C_KEY_MAP,
    fnv1a32,
    patternBytes,
    resolveModifiers,
    resolvePointerButtonCode,
    resolveW3cKeyCode,
    splitHostTimestampUs,
  };
});
