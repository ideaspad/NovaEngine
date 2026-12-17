// WEB-02: safe linear WASM memory view helper for the Nova browser shell.
// A view is always re-fetched from the live Emscripten HEAPU8 before use; no
// HEAP subarray, borrowed offset or pointer is retained across async work,
// memory growth or re-entrant JS/WASM callbacks.
(function (root, factory) {
  if (typeof module === 'object' && module.exports) {
    module.exports = factory();
  } else {
    root.NovaWebBridge = factory();
  }
})(typeof globalThis !== 'undefined' ? globalThis : this, function () {
  'use strict';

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
      const view = this.module.HEAPU8;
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
      if (!Number.isSafeInteger(offset) || !Number.isSafeInteger(length) ||
          offset < 0 || length < 0 || offset > view.byteLength || length > view.byteLength - offset) {
        throw new RangeError('linear memory range out of bounds');
      }
    }
    write(offset, bytes) {
      const view = this.refresh();
      this.validateRange(view, offset, bytes.length);
      view.set(bytes, offset);
      return view.byteLength;
    }
    read(offset, length) {
      const view = this.refresh();
      this.validateRange(view, offset, length);
      return view.slice(offset, offset + length);
    }
  }

  return { LinearMemoryView, fnv1a32, patternBytes };
});
