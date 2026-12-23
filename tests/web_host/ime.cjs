'use strict';

const assert = require('node:assert/strict');

// Use the exported host code, including its real UTF-8 staging path. Simulate
// the two-word C15 focus contract and a heap replacement on each allocation.
module.exports = function checkIme(host) {
  const previous = globalThis.document;
  const lifecycle = new AbortController();
  const doc = {
    body: { appendChild(node) { doc.editor = node; } },
    createElement(tag) {
      assert.equal(tag, 'textarea');
      return Object.assign(new EventTarget(), {
        style: {}, setAttribute() {},
        focus() { doc.activeElement = this; },
        remove() { doc.editor = null; },
      });
    },
  };
  const canvas = { width: 8192, height: 2000,
    getBoundingClientRect: () => ({ width: 5000, height: 1000, left: 3, top: 8 }) };
  const emit = (node, type, data, props) => node.dispatchEvent(
    Object.assign(new Event(type, { cancelable: true }), { data, ...props }));
  let lo = 1, hi = 0xf0000000, blocked = false, outstanding = 0;
  const edits = [];
  const mod = {
    HEAPU8: new Uint8Array(2048),
    lengthBytesUTF8: value => Buffer.byteLength(value),
    _malloc() { ++outstanding; mod.HEAPU8 = mod.HEAPU8.slice(); return 128; },
    stringToUTF8(value, ptr) { mod.HEAPU8.set(Buffer.from(value), ptr); },
    _free(ptr) { assert.equal(ptr, 128); --outstanding; },
    _nova_r2d_text_state() {
      if (!hi && !lo) return 0;
      new Uint32Array(mod.HEAPU8.buffer, 8, 2).set([lo, hi]);
      new Float32Array(mod.HEAPU8.buffer, 16, 3).set([4096, 60, 48]);
      return 8;
    },
    _nova_r2d_text_edit(h, l, op, ptr, len) {
      if (h !== hi || l !== lo) return 0;
      const text = Buffer.from(mod.HEAPU8.subarray(ptr, ptr + len)).toString();
      if (len > 16) return -1;
      edits.push([op, text]);
      return 1;
    },
  };
  globalThis.document = doc;
  try {
    const heldKeys = new Set();
    const bridge = host.createWebTextInput(mod, canvas, () => blocked, lifecycle.signal, heldKeys);
    bridge.sync();
    const a = doc.editor;
    assert.equal(a, doc.activeElement);
    assert.equal(a.style.left, '2503px');
    assert.equal(a.style.top, '38px');
    assert.equal(a.style.height, '24px');
    emit(a, 'compositionstart', '');
    emit(a, 'compositionupdate', 'ni');
    ++lo; // These consecutive generations collide if converted to one JS Number.
    emit(a, 'compositionend', '旧');
    bridge.sync();
    const b = doc.editor;
    assert.notEqual(a, b);
    emit(b, 'compositionstart', '');
    emit(a, 'compositionend', '');
    emit(b, 'compositionupdate', 'x'.repeat(17));
    emit(b, 'compositionupdate', 'xin');
    emit(b, 'compositionend', 'x'.repeat(17));
    emit(b, 'compositionend', '新');
    emit(b, 'input', '新', { inputType: 'insertFromComposition' });
    assert.equal(emit(b, 'beforeinput', '✨', { inputType: 'insertText' }), false);
    emit(b, 'input', '译', { inputType: 'insertFromPaste' });
    emit(b, 'compositionstart', '');
    emit(b, 'compositionend', '');
    blocked = true;
    emit(b, 'beforeinput', 'off', { inputType: 'insertText' });
    blocked = false;
    hi = lo = 0;
    bridge.sync();
    assert.equal(doc.editor, null);
    lo = 1;
    bridge.sync();
    const restored = doc.editor;
    assert.notEqual(a, restored);
    emit(a, 'beforeinput', 'old', { inputType: 'insertText' });
    emit(restored, 'beforeinput', '\u0000', { inputType: 'insertText' });
    // Editors can send an editing intent without a physical key.
    const commands = [];
    mod._nova_r2d_feed_key_mod = (key, down, repeat, mods) => {
      commands.push([key, down, repeat, mods]);
      return 1;
    };
    const action = (target, inputType, type = 'beforeinput', extra) =>
      emit(target, type, null, { inputType, ...extra });
    const prev = edits.length;
    const back = 'deleteContentBackward';
    const forward = 'deleteContentForward';
    assert.equal(action(restored, back), false);
    assert.deepEqual(commands, [[8, 1, 0, 0], [8, 0, 0, 0]]);
    action(restored, back, 'input'); // same edit, never a second deletion
    action(restored, forward, 'input'); // input-only fallback
    assert.equal(action(restored, 'insertLineBreak'), false);
    assert.equal(action(restored, 'insertParagraph'), false);
    assert.deepEqual(commands.splice(2), [
      [46, 1, 0, 0], [46, 0, 0, 0],
      [13, 1, 0, 0], [13, 0, 0, 0],
      [13, 1, 0, 0], [13, 0, 0, 0],
    ]);
    commands.length = 0;
    // Browser can omit the paired input when the hidden textarea is empty.
    restored.dispatchEvent(Object.assign(new Event('beforeinput'), { inputType: back }));
    assert.deepEqual(commands.splice(0), [[8, 1, 0, 0], [8, 0, 0, 0]]);
    restored.dispatchEvent(Object.assign(new Event('beforeinput'), { inputType: back }));
    action(restored, back, 'input');
    assert.deepEqual(commands.splice(0), [[8, 1, 0, 0], [8, 0, 0, 0]]);
    // A physical key can produce its own editing intent.
    for (const [code, type] of [[8, back], [46, forward], [13, 'insertLineBreak'], [136, 'insertParagraph']]) {
      heldKeys.add(code);
      action(restored, type);
      heldKeys.clear();
    }
    action(a, back);
    action(restored, back, 'beforeinput', { isComposing: true });
    blocked = true;
    action(restored, back);
    blocked = false;
    ++lo; // live DOM connection, stale engine target
    action(restored, forward);
    --lo;
    ++hi;
    action(restored, 'insertLineBreak');
    --hi;
    doc.activeElement = null;
    action(restored, forward);
    doc.activeElement = restored;
    assert.equal(edits.length, prev);
    assert.deepEqual(commands, []);
    lifecycle.abort();
    emit(restored, 'beforeinput', 'late', { inputType: 'insertText' });
    action(restored, back);
    assert.deepEqual(commands, []);
    assert.equal(doc.editor, null);
    assert.equal(outstanding, 0);
    assert.deepEqual(edits, [[1, ''], [1, 'ni'], [1, ''], [1, 'xin'], [2, '新'],
      [0, '✨'], [0, '译'], [1, ''], [3, '']]);
  } finally {
    lifecycle.abort();
    globalThis.document = previous;
  }
};
