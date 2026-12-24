'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');

function graphemeByteBoundaries(str) {
  const segmenter = new Intl.Segmenter(undefined, { granularity: 'grapheme' });
  const bounds = [0];
  let byteOffset = 0;
  for (const seg of segmenter.segment(str)) {
    byteOffset += Buffer.byteLength(seg.segment, 'utf8');
    bounds.push(byteOffset);
  }
  return bounds;
}

function prevClusterByte(str, byteOffset) {
  const bounds = graphemeByteBoundaries(str);
  let prev = 0;
  for (const b of bounds) {
    if (b >= byteOffset) return prev;
    prev = b;
  }
  return prev;
}

function nextClusterByte(str, byteOffset) {
  const bounds = graphemeByteBoundaries(str);
  for (const b of bounds) {
    if (b > byteOffset) return b;
  }
  return bounds[bounds.length - 1];
}

function checkClusterSelectionAndShortcuts(host) {
  const previousDoc = globalThis.document;
  const lifecycle = new AbortController();
  const doc = {
    body: { appendChild(node) { doc.editor = node; } },
    createElement(tag) {
      assert.equal(tag, 'textarea');
      return Object.assign(new EventTarget(), {
        style: {},
        value: '',
        setAttribute() {},
        focus() { doc.activeElement = this; },
        remove() { doc.editor = null; },
      });
    },
  };
  const canvas = {
    width: 640,
    height: 384,
    getBoundingClientRect: () => ({ width: 640, height: 384, left: 0, top: 0 }),
  };
  const emit = (node, type, data, props) => node.dispatchEvent(
    Object.assign(new Event(type, { cancelable: true }), { data, ...props }));

  let hi = 0x10000000, lo = 7, blocked = false, outstanding = 0;
  let text = '';
  let anchorByte = 0;
  let focusByte = 0;
  let composing = false;
  let preedit = '';
  const moveLog = [];
  const deleteLog = [];
  const replaceLog = [];
  let selectAllCalls = 0;
  let heapBuf = new Uint8Array(4096);
  let allocPtr = 256;

  function sliceUtf8(str, startB, endB) {
    return Buffer.from(str, 'utf8').subarray(startB, endB).toString('utf8');
  }
  function replaceUtf8Range(startB, endB, replacement) {
    const buf = Buffer.from(text, 'utf8');
    const rep = Buffer.from(replacement, 'utf8');
    text = Buffer.concat([buf.subarray(0, startB), rep, buf.subarray(endB)]).toString('utf8');
    anchorByte = focusByte = startB + rep.length;
  }
  function writeCString(str) {
    const bytes = Buffer.from(str, 'utf8');
    const p = 2048;
    heapBuf.set(bytes, p);
    heapBuf[p + bytes.length] = 0;
    return p;
  }

  const mod = {
    get HEAPU8() { return heapBuf; },
    lengthBytesUTF8: v => Buffer.byteLength(String(v || ''), 'utf8'),
    stringToUTF8: (v, ptr, maxBytes) => {
      const b = Buffer.from(String(v || ''), 'utf8');
      const n = Math.min(b.length, Math.max(0, maxBytes - 1));
      heapBuf.set(b.subarray(0, n), ptr);
      heapBuf[ptr + n] = 0;
    },
    UTF8ToString: ptr => {
      let end = ptr;
      while (end < heapBuf.length && heapBuf[end] !== 0) ++end;
      return Buffer.from(heapBuf.subarray(ptr, end)).toString('utf8');
    },
    _malloc(n) {
      ++outstanding;
      const p = allocPtr;
      allocPtr = (allocPtr + Math.max(1, n) + 7) & ~7;
      if (allocPtr > 1800) allocPtr = 256;
      return p;
    },
    _free() { --outstanding; },
    _nova_r2d_text_state() {
      if (!hi && !lo) return 0;
      new Uint32Array(heapBuf.buffer, 8, 2).set([lo, hi]);
      new Float32Array(heapBuf.buffer, 16, 3).set([120, 40, 22]);
      return 8;
    },
    _nova_r2d_text_edit(h, l, op, ptr, len) {
      if (h !== hi || l !== lo) return 0;
      const val = len > 0 ? Buffer.from(heapBuf.subarray(ptr, ptr + len)).toString('utf8') : '';
      if (op === 0) {
        const s = Math.min(anchorByte, focusByte);
        const e = Math.max(anchorByte, focusByte);
        replaceUtf8Range(s, e, val);
        return 1;
      }
      if (op === 1) {
        composing = true;
        preedit = val;
        return 1;
      }
      if (op === 2) {
        composing = false;
        preedit = '';
        const s = Math.min(anchorByte, focusByte);
        const e = Math.max(anchorByte, focusByte);
        replaceUtf8Range(s, e, val);
        return 1;
      }
      if (op === 3) {
        composing = false;
        preedit = '';
        return 1;
      }
      return -1;
    },
    _nova_r2d_text_select_all(h, l) {
      if (h !== hi || l !== lo) return 0;
      if (composing) return -1;
      ++selectAllCalls;
      anchorByte = 0;
      focusByte = Buffer.byteLength(text, 'utf8');
      return 1;
    },
    _nova_r2d_text_move_caret(h, l, moveOp, extendSel) {
      if (h !== hi || l !== lo) return 0;
      if (composing) return -1;
      moveLog.push([moveOp, Boolean(extendSel)]);
      const total = Buffer.byteLength(text, 'utf8');
      const s = Math.min(anchorByte, focusByte);
      const e = Math.max(anchorByte, focusByte);
      const hasSel = s !== e;
      let nextFocus = focusByte;
      if (moveOp === host.TEXT_CARET_MOVE.PREV_CLUSTER) {
        nextFocus = (!extendSel && hasSel) ? s : prevClusterByte(text, focusByte);
      } else if (moveOp === host.TEXT_CARET_MOVE.NEXT_CLUSTER) {
        nextFocus = (!extendSel && hasSel) ? e : nextClusterByte(text, focusByte);
      } else if (moveOp === host.TEXT_CARET_MOVE.LINE_START || moveOp === host.TEXT_CARET_MOVE.DOCUMENT_START) {
        nextFocus = 0;
      } else if (moveOp === host.TEXT_CARET_MOVE.LINE_END || moveOp === host.TEXT_CARET_MOVE.DOCUMENT_END) {
        nextFocus = total;
      } else if (moveOp === host.TEXT_CARET_MOVE.PREV_WORD) {
        nextFocus = 0;
      } else if (moveOp === host.TEXT_CARET_MOVE.NEXT_WORD) {
        nextFocus = total;
      }
      if (!extendSel) anchorByte = nextFocus;
      focusByte = nextFocus;
      return 1;
    },
    _nova_r2d_text_delete(h, l, dir, byWord) {
      if (h !== hi || l !== lo) return 0;
      if (composing) return -1;
      deleteLog.push([dir, Boolean(byWord)]);
      const s = Math.min(anchorByte, focusByte);
      const e = Math.max(anchorByte, focusByte);
      if (s !== e) {
        replaceUtf8Range(s, e, '');
        return 1;
      }
      if (dir < 0 && focusByte > 0) {
        const prev = prevClusterByte(text, focusByte);
        replaceUtf8Range(prev, focusByte, '');
      } else if (dir > 0 && focusByte < Buffer.byteLength(text, 'utf8')) {
        const next = nextClusterByte(text, focusByte);
        replaceUtf8Range(focusByte, next, '');
      }
      return 1;
    },
    _nova_r2d_text_delete_selection(h, l) {
      return mod._nova_r2d_text_delete(h, l, 0, 0);
    },
    _nova_r2d_text_replace_selection(h, l, ptr, len) {
      if (h !== hi || l !== lo) return 0;
      if (composing) return -1;
      const val = len > 0 ? Buffer.from(heapBuf.subarray(ptr, ptr + len)).toString('utf8') : '';
      replaceLog.push(val);
      const s = Math.min(anchorByte, focusByte);
      const e = Math.max(anchorByte, focusByte);
      replaceUtf8Range(s, e, val);
      return 1;
    },
    _nova_r2d_text_selection_json() {
      const s = Math.min(anchorByte, focusByte);
      const e = Math.max(anchorByte, focusByte);
      const total = Buffer.byteLength(text, 'utf8');
      return writeCString(JSON.stringify({
        focused: true,
        generationHi: hi,
        generationLo: lo,
        selection: {
          anchorByte,
          focusByte,
          startByte: s,
          endByte: e,
          textLengthBytes: total,
          hasSelection: s !== e,
          clusterCount: graphemeByteBoundaries(text).length - 1,
        },
        ime: { composing, preeditUtf8: preedit, preeditBytes: Buffer.byteLength(preedit, 'utf8') },
      }));
    },
  };

  globalThis.document = doc;
  try {
    const heldKeys = new Set();
    const bridge = host.createWebTextInput(mod, canvas, () => blocked, lifecycle.signal, heldKeys);
    bridge.sync();
    const node = doc.editor;
    assert.ok(node);

    // 1. IME composition commit without double-committing trailing input events
    emit(node, 'compositionstart', '');
    assert.equal(bridge.isComposing(), true);
    emit(node, 'compositionupdate', 'nihao');
    // Keys pressed during composition must be swallowed without altering selection
    let prevented = false;
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'ArrowLeft', key: 'ArrowLeft', shiftKey: true,
      preventDefault() { prevented = true; },
    }), true);
    assert.equal(moveLog.length, 0, 'arrow keys during IME composition must not move caret');
    emit(node, 'compositionend', '你好');
    assert.equal(bridge.isComposing(), false);
    assert.equal(text, '你好');
    // Trailing browser input events after compositionend (both insertFromComposition & WebKit insertText)
    emit(node, 'input', '你好', { inputType: 'insertFromComposition' });
    emit(node, 'input', '你好', { inputType: 'insertText' });
    assert.equal(text, '你好', 'IME commit must never double-commit characters');

    // 2. IME composition cancel (empty compositionend + blur cancel)
    emit(node, 'compositionstart', '');
    emit(node, 'compositionupdate', 'temp');
    assert.equal(bridge.getSelection().ime.composing, true);
    emit(node, 'compositionend', '');
    assert.equal(bridge.isComposing(), false);
    assert.equal(bridge.getSelection().ime.composing, false);
    assert.equal(text, '你好');
    emit(node, 'compositionstart', '');
    emit(node, 'compositionupdate', 'aborted');
    emit(node, 'blur', null);
    assert.equal(bridge.isComposing(), false);
    assert.equal(bridge.getSelection().ime.composing, false);
    assert.equal(text, '你好');

    // 3. Select-All (Ctrl+A) + Replace with combining mark & ZWJ emoji clusters
    const combiningE = 'e\u0301'; // 3 UTF-8 bytes
    const zwjFamily = '\u{1F468}\u200D\u{1F469}\u200D\u{1F467}\u200D\u{1F466}'; // 25 UTF-8 bytes
    const sample = 'A' + combiningE + zwjFamily + 'B';
    prevented = false;
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'KeyA', key: 'a', ctrlKey: true,
      preventDefault() { prevented = true; },
    }), true);
    assert.equal(prevented, true);
    assert.equal(selectAllCalls, 1);
    assert.equal(bridge.getSelection().selection.hasSelection, true);
    emit(node, 'beforeinput', sample, { inputType: 'insertText' });
    assert.equal(text, sample);
    assert.equal(bridge.getSelection().selection.clusterCount, 4);
    assert.equal(bridge.getSelection().selection.hasSelection, false);

    // 4. Shift+ArrowLeft selection across combining & ZWJ clusters + Backspace deletion
    // Move left once past 'B'
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'ArrowLeft', key: 'ArrowLeft', preventDefault() {},
    }), true);
    // Shift+ArrowLeft once selects the entire 25-byte ZWJ family emoji atomically
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'ArrowLeft', key: 'ArrowLeft', shiftKey: true, preventDefault() {},
    }), true);
    let sel = bridge.getSelection().selection;
    assert.equal(sel.hasSelection, true);
    assert.equal(sliceUtf8(text, sel.startByte, sel.endByte), zwjFamily);
    // Shift+ArrowLeft a second time extends selection to include combining cluster 'e\u0301'
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'ArrowLeft', key: 'ArrowLeft', shiftKey: true, preventDefault() {},
    }), true);
    sel = bridge.getSelection().selection;
    assert.equal(sliceUtf8(text, sel.startByte, sel.endByte), combiningE + zwjFamily);
    // Backspace deletes both selected clusters atomically, leaving 'AB' with zero orphaned marks
    prevented = false;
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'Backspace', key: 'Backspace',
      preventDefault() { prevented = true; },
    }), true);
    assert.equal(prevented, true);
    assert.equal(text, 'AB');
    assert.equal(bridge.getSelection().selection.hasSelection, false);

    // Backspace without selection deletes a full ZWJ emoji cluster in a single press
    assert.equal(bridge.replaceSelection(zwjFamily), true);
    assert.equal(text, 'A' + zwjFamily + 'B');
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'Backspace', key: 'Backspace', preventDefault() {},
    }), true);
    assert.equal(text, 'AB', 'single Backspace must delete entire 25-byte ZWJ cluster');

    // 5. Home / Shift+End / Shift+ArrowUp / Shift+ArrowDown / Ctrl+ArrowRight / Delete routing
    moveLog.length = 0;
    assert.equal(bridge.handleKeyDown({ target: node, code: 'Home', key: 'Home', preventDefault() {} }), true);
    assert.equal(bridge.handleKeyDown({ target: node, code: 'End', key: 'End', shiftKey: true, preventDefault() {} }), true);
    assert.equal(bridge.handleKeyDown({ target: node, code: 'ArrowUp', key: 'ArrowUp', shiftKey: true, preventDefault() {} }), true);
    assert.equal(bridge.handleKeyDown({ target: node, code: 'ArrowDown', key: 'ArrowDown', shiftKey: true, preventDefault() {} }), true);
    assert.equal(bridge.handleKeyDown({ target: node, code: 'ArrowRight', key: 'ArrowRight', ctrlKey: true, shiftKey: true, preventDefault() {} }), true);
    assert.deepEqual(moveLog, [
      [host.TEXT_CARET_MOVE.LINE_START, false],
      [host.TEXT_CARET_MOVE.LINE_END, true],
      [host.TEXT_CARET_MOVE.LINE_UP, true],
      [host.TEXT_CARET_MOVE.LINE_DOWN, true],
      [host.TEXT_CARET_MOVE.NEXT_WORD, true],
    ]);

    // 6. macOS Cmd+A Select-All + Replace
    assert.equal(bridge.handleKeyDown({
      target: node, code: 'KeyA', key: 'a', metaKey: true, preventDefault() {},
    }), true);
    assert.equal(selectAllCalls, 2);
    assert.equal(bridge.replaceSelection('NovaWave3'), true);
    assert.equal(text, 'NovaWave3');
    // Delete selection when collapsed is a safe no-op, Delete forward removes next cluster
    assert.equal(bridge.handleKeyDown({ target: node, code: 'Home', key: 'Home', preventDefault() {} }), true);
    assert.equal(bridge.handleKeyDown({ target: node, code: 'Delete', key: 'Delete', preventDefault() {} }), true);
    assert.equal(text, 'ovaWave3');

    // 7. Stale generation must reject selection/navigation/delete cleanly
    ++lo;
    assert.equal(bridge.selectAll(), false);
    assert.equal(bridge.moveCaret(host.TEXT_CARET_MOVE.LINE_END, true), false);
    assert.equal(bridge.deleteText(-1, false), false);
    assert.equal(text, 'ovaWave3');

    // 8. Theme/UI identifier validator & C++ template zero-STL/export sanity check
    assert.equal(host.isValidUiThemeId('default'), true);
    assert.equal(host.isValidUiThemeId('dark'), true);
    assert.equal(host.isValidUiThemeId('nova-dark'), true);
    assert.equal(host.isValidUiThemeId('high_contrast'), true);
    assert.equal(host.isValidUiThemeId(''), false);
    assert.equal(host.isValidUiThemeId('../escape'), false);
    assert.equal(host.isValidUiThemeId('a'.repeat(64)), false);
    assert.equal(host.isValidUiThemeId('bad\0theme'), false);
    assert.equal(host.isValidUiIdentifier('party_chat'), true);
    assert.equal(host.isValidUiIdentifier('hud.rich_msg-1'), true);
    assert.equal(host.isValidUiIdentifier('../bad'), false);
    assert.equal(host.isValidUiIdentifier('<script>'), false);

    const cppPath = path.resolve(__dirname, '../../templates/web/runtime2d_main.cpp.tmpl');
    if (fs.existsSync(cppPath)) {
      const cpp = fs.readFileSync(cppPath, 'utf8');
      for (const exp of [
        'nova_r2d_text_select_all',
        'nova_r2d_text_move_caret',
        'nova_r2d_text_delete',
        'nova_r2d_text_delete_selection',
        'nova_r2d_text_replace_selection',
        'nova_r2d_text_selection_json',
        'nova_r2d_switch_ui_theme',
        'nova_r2d_active_ui_theme',
        'SwitchRuntimeUiTheme',
        'nova_r2d_ui_rich_text_set',
        'nova_r2d_chat_create',
        'nova_r2d_chat_push',
        'nova_r2d_chat_stats_json',
        'SetRuntimeUiRichText',
        'CreateRuntimeUiChatLog',
        'PushRuntimeUiChatMessage',
        'QueryRuntimeUiChatLogStats',
      ]) {
        assert.ok(cpp.includes(exp), `runtime2d_main.cpp.tmpl missing ${exp}`);
      }
      assert.doesNotMatch(cpp, /#include\s*<(vector|string|unordered_map|map|set|algorithm|memory|functional|optional|iostream)>/,
        'runtime2d_main.cpp.tmpl must remain strictly zero-STL (ADR-0012)');
      assert.doesNotMatch(cpp, /#include\s*["<](?:.*\/)?ui_dom\.hpp[">]/,
        'runtime2d_main.cpp.tmpl must not leak private nova_ui headers');
    }

    lifecycle.abort();
    assert.equal(outstanding, 0);
  } finally {
    lifecycle.abort();
    globalThis.document = previousDoc;
  }
}

// Use the exported host code, including its real UTF-8 staging path. Simulate
// the two-word C15 focus contract and a heap replacement on each allocation.
function checkIme(host) {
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
  checkClusterSelectionAndShortcuts(host);
}

module.exports = checkIme;

if (require.main === module) {
  const tmplPath = path.resolve(__dirname, '../../templates/web/runtime2d_host.js.tmpl');
  const src = fs.readFileSync(tmplPath, 'utf8')
    .replace(/\{\{DYNAMIC_SCRIPT_ALLOWED\}\}/g, 'false')
    .replace(/\{\{PRESENTATION_SPINE_ENABLED\}\}/g, '0')
    .replace(/\{\{PRESENTATION_SPINE_REQUIRED\}\}/g, '0')
    .replace(/\{\{PRESENTATION_SPINE_OFFICIAL\}\}/g, '0')
    .replace(/\{\{[A-Z0-9_]+\}\}/g, 'test');
  const modObj = { exports: {} };
  const wrapper = vm.runInThisContext(`(function(module, exports, require) {\n${src}\n})`, { filename: tmplPath });
  wrapper(modObj, modObj.exports, require);
  checkIme(modObj.exports);
  console.log('Web IME, cluster-safe selection, shortcut routing, and theme ID checks passed');
}
