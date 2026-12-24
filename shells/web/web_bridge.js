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

  const MAX_KEY_CODE_LENGTH = 32;
  const MAX_BRIDGE_STRING_LENGTH = 65536;
  const MAX_PATTERN_BYTES = 64 * 1024 * 1024;
  const MAX_SURFACE_DIMENSION = 16384;
  const MAX_SURFACE_DPR = 16;
  const MAX_POINTER_ID = 0x7fffffff;
  const MAX_UINT64_BIGINT = 0xffffffffffffffffn;

  function resolveW3cKeyCode(code) {
    if (typeof code !== 'string' || code.length === 0 || code.length > MAX_KEY_CODE_LENGTH) {
      return 0;
    }
    return Object.prototype.hasOwnProperty.call(W3C_KEY_MAP, code) ? W3C_KEY_MAP[code] : 0;
  }

  function validateBridgeString(value, maxLength = MAX_BRIDGE_STRING_LENGTH) {
    if (typeof value !== 'string') {
      return false;
    }
    const limit = Number.isSafeInteger(maxLength) && maxLength >= 0 ? maxLength : MAX_BRIDGE_STRING_LENGTH;
    if (value.length > limit) {
      return false;
    }
    for (let i = 0; i < value.length; ++i) {
      const cu = value.charCodeAt(i);
      if (cu === 0) {
        return false;
      }
      if (cu >= 0xd800 && cu <= 0xdbff) {
        if (i + 1 >= value.length) {
          return false;
        }
        const next = value.charCodeAt(i + 1);
        if (next < 0xdc00 || next > 0xdfff) {
          return false;
        }
        ++i;
      } else if (cu >= 0xdc00 && cu <= 0xdfff) {
        return false;
      }
    }
    return true;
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
      try {
        if (ev.getModifierState('CapsLock')) bits |= MODIFIER_BITS.CAPS_LOCK;
        if (ev.getModifierState('NumLock')) bits |= MODIFIER_BITS.NUM_LOCK;
      } catch (_) {
        // Synthetic or detached event objects may throw on getModifierState.
      }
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

  function validateKeyInput(ev) {
    if (!ev || typeof ev !== 'object') {
      return { ok: false, keyCode: 0, repeat: false, modifiers: MODIFIER_BITS.NONE };
    }
    const keyCode = resolveW3cKeyCode(ev.code);
    if (keyCode === 0) {
      return { ok: false, keyCode: 0, repeat: false, modifiers: MODIFIER_BITS.NONE };
    }
    return {
      ok: true,
      keyCode,
      repeat: Boolean(ev.repeat),
      modifiers: resolveModifiers(ev),
    };
  }

  function validatePointerInput(ev) {
    if (!ev || typeof ev !== 'object') {
      return { ok: false, x: 0, y: 0, pointerId: -1, buttonCode: 0 };
    }
    const x = ev.x;
    const y = ev.y;
    const pointerId = ev.pointerId;
    if (
      typeof x !== 'number' ||
      typeof y !== 'number' ||
      !Number.isFinite(x) ||
      !Number.isFinite(y) ||
      !Number.isSafeInteger(pointerId) ||
      pointerId < 0 ||
      pointerId > MAX_POINTER_ID
    ) {
      return { ok: false, x: 0, y: 0, pointerId: -1, buttonCode: 0 };
    }
    const buttonCode = ev.button === undefined ? 0 : resolvePointerButtonCode(ev.button);
    return { ok: true, x, y, pointerId, buttonCode };
  }

  function validateWheelInput(ev) {
    if (!ev || typeof ev !== 'object') {
      return { ok: false, deltaX: 0, deltaY: 0, x: 0, y: 0, modifiers: MODIFIER_BITS.NONE };
    }
    const { deltaX, deltaY, x, y } = ev;
    if (
      typeof deltaX !== 'number' ||
      typeof deltaY !== 'number' ||
      typeof x !== 'number' ||
      typeof y !== 'number' ||
      !Number.isFinite(deltaX) ||
      !Number.isFinite(deltaY) ||
      !Number.isFinite(x) ||
      !Number.isFinite(y)
    ) {
      return { ok: false, deltaX: 0, deltaY: 0, x: 0, y: 0, modifiers: MODIFIER_BITS.NONE };
    }
    return {
      ok: true,
      deltaX,
      deltaY,
      x,
      y,
      modifiers: resolveModifiers(ev),
    };
  }

  // Deterministic backing-store sizing matching WebShell::CommitSurfaceWithSafeArea.
  function computeBackingStoreSize(
    logicalWidth,
    logicalHeight,
    dpr,
    maxDim = MAX_SURFACE_DIMENSION,
    maxDpr = MAX_SURFACE_DPR
  ) {
    if (
      typeof logicalWidth !== 'number' ||
      typeof logicalHeight !== 'number' ||
      typeof dpr !== 'number' ||
      !Number.isFinite(logicalWidth) ||
      !Number.isFinite(logicalHeight) ||
      !Number.isFinite(dpr) ||
      !Number.isSafeInteger(maxDim) ||
      maxDim < 1 ||
      !Number.isFinite(maxDpr) ||
      !(maxDpr > 0)
    ) {
      return null;
    }
    const lw = Math.round(logicalWidth);
    const lh = Math.round(logicalHeight);
    if (lw < 1 || lh < 1 || lw > maxDim || lh > maxDim || !(dpr > 0) || dpr > maxDpr) {
      return null;
    }
    const maxPhys = maxDim * Math.ceil(maxDpr);
    const pw = Math.max(1, Math.min(maxPhys, Math.floor(lw * dpr + 0.5)));
    const ph = Math.max(1, Math.min(maxPhys, Math.floor(lh * dpr + 0.5)));
    return {
      logicalWidth: lw,
      logicalHeight: lh,
      physicalWidth: pw,
      physicalHeight: ph,
      dpr,
    };
  }

  function createLifecycleState() {
    return {
      suspendMask: SUSPEND_REASON.NONE,
      contextLost: false,
      awaitingFirstFrame: true,
      deviceGeneration: 1,
    };
  }

  function reduceLifecycleEvent(state, event) {
    const base = state && typeof state === 'object' ? state : createLifecycleState();
    let suspendMask = (base.suspendMask >>> 0) & 0x3f;
    let contextLost = Boolean(base.contextLost);
    let awaitingFirstFrame = Boolean(base.awaitingFirstFrame);
    let deviceGeneration =
      Number.isSafeInteger(base.deviceGeneration) && base.deviceGeneration >= 1 ? base.deviceGeneration : 1;

    if (!event || typeof event !== 'object' || typeof event.type !== 'string') {
      return { suspendMask, contextLost, awaitingFirstFrame, deviceGeneration };
    }

    switch (event.type) {
      case 'visibilitychange':
        if (event.hidden) {
          suspendMask |= SUSPEND_REASON.HIDDEN;
        } else {
          suspendMask &= ~SUSPEND_REASON.HIDDEN;
        }
        break;
      case 'blur':
        suspendMask |= SUSPEND_REASON.BLUR;
        break;
      case 'focus':
        suspendMask &= ~SUSPEND_REASON.BLUR;
        break;
      case 'surface_zero':
        suspendMask |= SUSPEND_REASON.SURFACE_LOST;
        break;
      case 'surface_restored':
        suspendMask &= ~SUSPEND_REASON.SURFACE_LOST;
        break;
      case 'webglcontextlost':
        suspendMask |= SUSPEND_REASON.DEVICE_LOST;
        contextLost = true;
        awaitingFirstFrame = true;
        break;
      case 'webglcontextrestored':
        if (contextLost) {
          contextLost = false;
          suspendMask &= ~SUSPEND_REASON.DEVICE_LOST;
          awaitingFirstFrame = true;
          ++deviceGeneration;
        }
        break;
      case 'firstframe':
        if (!contextLost && suspendMask === SUSPEND_REASON.NONE) {
          awaitingFirstFrame = false;
        }
        break;
      default:
        break;
    }

    return {
      suspendMask: suspendMask >>> 0,
      contextLost,
      awaitingFirstFrame,
      deviceGeneration,
    };
  }

  // Lossless 64-bit unsigned microsecond split matching nova::input::ComposeHostUs.
  function splitHostTimestampUs(rawUs) {
    if (typeof rawUs === 'bigint') {
      const clamped = rawUs < 0n ? 0n : rawUs > MAX_UINT64_BIGINT ? MAX_UINT64_BIGINT : rawUs;
      return {
        hi: Number((clamped >> 32n) & 0xffffffffn) >>> 0,
        lo: Number(clamped & 0xffffffffn) >>> 0,
      };
    }
    let us;
    if (typeof rawUs === 'number' && Number.isFinite(rawUs) && rawUs >= 0) {
      us = Math.floor(Math.min(rawUs, Number.MAX_SAFE_INTEGER));
    } else {
      const nowMs =
        globalThis.performance && typeof globalThis.performance.now === 'function'
          ? globalThis.performance.now()
          : Date.now();
      us = Number.isFinite(nowMs) && nowMs >= 0 ? Math.floor(Math.min(nowMs * 1000, Number.MAX_SAFE_INTEGER)) : 0;
    }
    const hi = Math.floor(us / 4294967296) >>> 0;
    const lo = (us - hi * 4294967296) >>> 0;
    return { hi, lo };
  }

  function fnv1a32(bytes) {
    if (!bytes || typeof bytes.length !== 'number' || !Number.isSafeInteger(bytes.length) || bytes.length < 0) {
      throw new TypeError('bytes must be a Uint8Array or array-like');
    }
    let hash = 2166136261 >>> 0;
    for (let i = 0; i < bytes.length; ++i) {
      hash ^= bytes[i] & 0xff;
      hash = Math.imul(hash, 16777619) >>> 0;
    }
    return hash >>> 0;
  }

  function patternBytes(length, seed) {
    if (!Number.isSafeInteger(length) || length < 0 || length > MAX_PATTERN_BYTES) {
      throw new RangeError('patternBytes length out of range');
    }
    const out = new Uint8Array(length);
    const s = seed | 0;
    for (let i = 0; i < length; ++i) {
      out[i] = (Math.imul(i + 1, s) + 11) & 0xff;
    }
    return out;
  }

  function toByteView(bytes) {
    if (bytes instanceof Uint8Array) {
      if (bytes.buffer && bytes.buffer.detached) {
        throw new TypeError('source buffer is detached');
      }
      return bytes;
    }
    if (ArrayBuffer.isView(bytes)) {
      if (bytes.buffer && bytes.buffer.detached) {
        throw new TypeError('source buffer is detached');
      }
      return new Uint8Array(bytes.buffer, bytes.byteOffset, bytes.byteLength);
    }
    return null;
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
      if (!(view instanceof Uint8Array) || (view.buffer && view.buffer.detached)) {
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
      const src = toByteView(bytes);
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
      let src = null;
      try {
        src = toByteView(bytes);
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
      if (!src) {
        if (typeof release === 'function') release(ticket);
        throw new TypeError('bytes must be a Uint8Array or ArrayBufferView');
      }
      let rc;
      try {
        const offset = getOffset(ticket);
        const capacity = getCapacity(ticket);
        if (!Number.isSafeInteger(capacity) || capacity < 0 || capacity > 0xffffffff || src.byteLength > capacity) {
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
    MAX_BRIDGE_STRING_LENGTH,
    MAX_KEY_CODE_LENGTH,
    MAX_PATTERN_BYTES,
    MAX_SURFACE_DIMENSION,
    MAX_SURFACE_DPR,
    MODIFIER_BITS,
    SUSPEND_REASON,
    W3C_KEY_MAP,
    computeBackingStoreSize,
    createLifecycleState,
    fnv1a32,
    patternBytes,
    reduceLifecycleEvent,
    resolveModifiers,
    resolvePointerButtonCode,
    resolveW3cKeyCode,
    splitHostTimestampUs,
    validateBridgeString,
    validateKeyInput,
    validatePointerInput,
    validateWheelInput,
  };
});
