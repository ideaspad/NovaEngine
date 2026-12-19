'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { createHash } = require('node:crypto');
const [out, base] = process.argv.slice(2);
const host = require(path.join(out, 'nova_web_host.js'));
const config = host.NOVA_WEB_HOST_CONFIG;
const manifestPath = path.join(out, 'build-manifest.json');
const manifestBytes = fs.readFileSync(manifestPath);
const manifest = JSON.parse(manifestBytes);
const wasmPath = path.join(out, config.wasmModule);
const hasWasm = fs.existsSync(wasmPath);
const wasm = hasWasm ? fs.readFileSync(wasmPath) : null;
const packPath = path.join(out, 'content/bootstrap.pak');
const pack = fs.readFileSync(packPath);

function checkStandaloneLinearMemory() {
  const { LinearMemoryView } = require('../../shells/web/web_bridge.js');
  const module = { HEAPU8: new Uint8Array(16) };
  const memory = new LinearMemoryView(module);
  const payload = Uint8Array.of(17, 23);
  let releases = 0;
  const release = () => { ++releases; };
  for (const bad of [NaN, Infinity, 0.5, -1, 2 ** 32, '0']) {
    assert.throws(() => memory.read(bad, 1), RangeError);
    assert.throws(() => memory.write(bad, payload), RangeError);
    const before = releases;
    assert.throws(() => memory.writeWithTicket(7, payload, () => bad, () => 2, assert.fail, release), RangeError);
    assert.throws(() => memory.writeWithTicket(7, payload, () => 0, () => bad, assert.fail, release), RangeError);
    assert.equal(releases, before + 2);
    assert.equal(module.HEAPU8[0], 0);
  }
  const before = releases;
  assert.throws(() => memory.writeWithTicket(8, payload, () => 14, () => 2, () => -1, () => {
    ++releases;
    throw new Error('release fault');
  }), /release fault/);
  assert.equal(releases, before + 1);
  assert.equal(memory.writeWithTicket(9, payload, () => 30, () => {
    module.HEAPU8 = new Uint8Array(32);
    return 2;
  }, () => 0, release), 0);
  assert.deepEqual(memory.read(30, 2), payload);
  assert.equal(releases, before + 1);
}

function makeFakeDomAndGl() {
  const winListeners = new Map();
  const docListeners = new Map();
  const canvasListeners = new Map();
  function add(map, type, fn, opts) {
    if (!map.has(type)) map.set(type, []);
    const arr = map.get(type);
    arr.push(fn);
    if (opts?.signal) {
      opts.signal.addEventListener('abort', () => {
        const idx = arr.indexOf(fn);
        if (idx >= 0) arr.splice(idx, 1);
      }, { once: true });
    }
  }
  function emit(map, type, ev = {}) {
    const arr = (map.get(type) || []).slice();
    for (const fn of arr) fn(ev);
  }
  let glLost = false;
  let glGetErrorCalls = 0;
  const fakeGl = {
    isContextLost: () => glLost,
    getError: () => { ++glGetErrorCalls; return 0; },
    getExtension: name => name === 'WEBGL_lose_context' ? {
      loseContext() {
        glLost = true;
        emit(canvasListeners, 'webglcontextlost', { preventDefault() {} });
      },
      restoreContext() {
        glLost = false;
        emit(canvasListeners, 'webglcontextrestored', {});
      },
    } : null,
  };
  let statusWrites = 0;
  const statusEl = {
    dataset: {},
    hidden: false,
    _text: '',
    get textContent() { return this._text; },
    set textContent(v) { ++statusWrites; this._text = v; this.button = null; this.reloadButton = null; },
    prepend(button) {
      assert.equal(this.button, null);
      this.button = button;
      button.remove = () => { if (this.button === button) this.button = null; };
    },
    append(button) {
      assert.equal(this.reloadButton, null);
      this.reloadButton = button;
      button.remove = () => { if (this.reloadButton === button) this.reloadButton = null; };
    },
  };
  const canvasEl = {
    width: 640,
    height: 384,
    clientWidth: 640,
    clientHeight: 384,
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 640, height: 384 }),
    getContext: (type) => type === 'webgl2' ? fakeGl : null,
    addEventListener: (t, fn, o) => add(canvasListeners, t, fn, o),
    setPointerCapture: () => {},
    releasePointerCapture: () => {},
    hasPointerCapture: () => false,
    focus() { doc.activeElement = this; },
  };
  const doc = {
    hidden: false,
    documentElement: {},
    head: { appendChild() {} },
    createElement(tag) {
      assert.equal(tag, 'button');
      return { style: {}, focus() { doc.activeElement = this; } };
    },
    getElementById: id => id === 'nova-canvas' ? canvasEl : (id === 'nova-status' ? statusEl : null),
    addEventListener: (t, fn, o) => add(docListeners, t, fn, o),
  };
  const win = {
    addEventListener: (t, fn, o) => add(winListeners, t, fn, o),
  };
  const rafQueue = [];
  let nextRaf = 1;
  return {
    win, doc, canvasEl, statusEl, fakeGl,
    emitWin: (t, e) => emit(winListeners, t, e),
    emitDoc: (t, e) => emit(docListeners, t, e),
    emitCanvas: (t, e) => emit(canvasListeners, t, e),
    setGlLost: v => { glLost = v; },
    getGlErrorCalls: () => glGetErrorCalls,
    getStatusWrites: () => statusWrites,
    resetStatusWrites: () => { statusWrites = 0; },
    requestAnimationFrame: fn => { const id = nextRaf++; rafQueue.push({ id, fn }); return id; },
    cancelAnimationFrame: id => {
      const idx = rafQueue.findIndex(x => x.id === id);
      if (idx >= 0) rafQueue.splice(idx, 1);
    },
    flushRaf: (nowMs) => {
      const batch = rafQueue.splice(0, rafQueue.length);
      for (const item of batch) item.fn(nowMs);
    },
  };
}

function makeMockWasmModule({ renderScript = [1], growHeapOnBeginWrite = false } = {}) {
  let heapBuf = new ArrayBuffer(1024 * 1024);
  let heapU8 = new Uint8Array(heapBuf);
  let bump = 1024;
  let lastError = '';
  let snapshotCalls = 0;
  let advanceCalls = 0;
  let renderCalls = 0;
  let devGen = 1;
  let surfVer = 1;
  let paused = false;
  let contextLost = false;
  const keyEvents = [];
  const touchEvents = [];
  const wheelEvents = [];
  const cancelEvents = [];
  const asyncStaging = new Map();
  let nextTok = 1;
  const asyncCommits = [];
  const asyncFails = [];
  const completions = new Map();
  function complete(request) {
    completions.get(request)?.();
    completions.delete(request);
  }
  function waitForCompletion(request) {
    return new Promise((resolve, reject) => {
      const timer = setTimeout(() => reject(new Error('AsyncVFS timeout for request ' + request)), 5000);
      completions.set(request, () => { clearTimeout(timer); resolve(); });
    });
  }

  const allocStr = s => {
    const bytes = Buffer.from(String(s || ''), 'utf8');
    const p = bump;
    bump = (bump + bytes.length + 1 + 7) & ~7;
    heapU8.set(bytes, p);
    heapU8[p + bytes.length] = 0;
    return p;
  };
  const readStr = (ptr, maxLen) => {
    let end = ptr;
    const limit = typeof maxLen === 'number' ? Math.min(heapU8.length, ptr + maxLen) : heapU8.length;
    while (end < limit && heapU8[end] !== 0) ++end;
    return Buffer.from(heapU8.subarray(ptr, end)).toString('utf8');
  };

  const mod = {
    get HEAPU8() { return heapU8; },
    lengthBytesUTF8: s => Buffer.byteLength(String(s || ''), 'utf8'),
    stringToUTF8: (s, ptr, maxBytes) => {
      const b = Buffer.from(String(s || ''), 'utf8');
      const n = Math.min(b.length, Math.max(0, maxBytes - 1));
      heapU8.set(b.subarray(0, n), ptr);
      heapU8[ptr + n] = 0;
    },
    UTF8ToString: readStr,
    _malloc: n => {
      const p = bump;
      bump = (bump + Math.max(1, n) + 7) & ~7;
      return p;
    },
    _free: () => {},
    _nova_r2d_init: () => 1,
    _nova_r2d_shutdown: () => allocStr(JSON.stringify({ deviceClean: true, liveResources: 0, pendingDeferred: 0 })),
    _nova_r2d_last_error: () => allocStr(lastError),
    _nova_r2d_device_generation: () => devGen,
    _nova_r2d_surface_version: () => surfVer,
    _nova_r2d_width: () => 640,
    _nova_r2d_height: () => 384,
    _nova_r2d_render: () => {
      ++renderCalls;
      return renderScript.length > 1 ? renderScript.shift() : renderScript[0];
    },
    _nova_r2d_advance_frame: () => {
      ++advanceCalls;
      return 1;
    },
    _nova_r2d_step_fixed: () => 1,
    _nova_r2d_set_paused: p => { paused = Boolean(p); },
    _nova_r2d_set_suspend_reason: () => 1,
    _nova_r2d_update_surface: () => { ++surfVer; return 1; },
    _nova_r2d_load_level: () => 1,
    _nova_r2d_restart: () => 1,
    _nova_r2d_context_lost: () => { contextLost = true; return 1; },
    _nova_r2d_context_restored: () => { contextLost = false; ++devGen; return 1; },
    _nova_r2d_feed_key_mod: (code, down, repeat, mods) => {
      keyEvents.push({ code, down: Boolean(down), repeat: Boolean(repeat), mods });
      return 1;
    },
    _nova_r2d_feed_key: (code, down, repeat) => {
      keyEvents.push({ code, down: Boolean(down), repeat: Boolean(repeat), mods: 0 });
      return 1;
    },
    _nova_r2d_feed_pointer_move: () => 1,
    _nova_r2d_feed_pointer_button: () => 1,
    _nova_r2d_feed_touch: (kind, x, y, pid, hi, lo, code) => {
      touchEvents.push({ kind, x, y, pid, code });
      return 1;
    },
    _nova_r2d_feed_wheel: (dx, dy, x, y) => {
      wheelEvents.push({ dx, dy, x, y });
      return 1;
    },
    _nova_r2d_feed_pointer_cancel: (pid, x, y, hi, lo, isTouch) => {
      cancelEvents.push({ pid, x, y, isTouch: Boolean(isTouch) });
      return 1;
    },
    _nova_r2d_async_vfs_begin_write: (sHi, sLo, wHi, wLo, rHi, rLo, vHi, vLo, len) => {
      if (growHeapOnBeginWrite) {
        // Simulate WASM memory.grow detaching old HEAPU8 ArrayBuffer!
        const nextBuf = new ArrayBuffer(heapBuf.byteLength * 2);
        const nextU8 = new Uint8Array(nextBuf);
        nextU8.set(heapU8);
        heapBuf = nextBuf;
        heapU8 = nextU8;
      }
      const ptr = len > 0 ? mod._malloc(len) : 0;
      const tok = nextTok++;
      asyncStaging.set(tok, {
        ticket: [sHi, sLo, wHi, wLo, rHi, rLo, vHi, vLo],
        ptr,
        cap: len,
      });
      return tok;
    },
    _nova_r2d_async_vfs_staging_ptr: tok => asyncStaging.get(tok)?.ptr || 0,
    _nova_r2d_async_vfs_staging_cap: tok => asyncStaging.get(tok)?.cap || 0,
    _nova_r2d_async_vfs_commit_write: (tok, actualBytes) => {
      const rec = asyncStaging.get(tok);
      asyncStaging.delete(tok);
      if (!rec) return 0;
      const copied = Buffer.from(heapU8.subarray(rec.ptr, rec.ptr + actualBytes));
      asyncCommits.push({ ticket: rec.ticket, bytes: copied });
      complete(rec.ticket[5]);
      return 1;
    },
    _nova_r2d_async_vfs_abort_write: (tok, err) => {
      const rec = asyncStaging.get(tok);
      asyncStaging.delete(tok);
      asyncFails.push({ ticket: rec?.ticket || null, err, aborted: true });
      if (rec) complete(rec.ticket[5]);
      return 1;
    },
    _nova_r2d_async_vfs_fail: (sHi, sLo, wHi, wLo, rHi, rLo, vHi, vLo, err) => {
      asyncFails.push({ ticket: [sHi, sLo, wHi, wLo, rHi, rLo, vHi, vLo], err, aborted: false });
      complete(rLo);
      return 1;
    },
    _nova_r2d_snapshot_json: () => {
      ++snapshotCalls;
      return allocStr(JSON.stringify({
        initialized: true,
        paused,
        manualPaused: paused,
        deviceLost: contextLost,
        surfaceVersion: surfVer,
        webgl2: { isWebGL2: true, contextLost, deviceGeneration: devGen, glError: 0 },
      }));
    },
  };
  return {
    mod,
    stats: {
      get snapshotCalls() { return snapshotCalls; },
      resetSnapshotCalls() { snapshotCalls = 0; },
      get advanceCalls() { return advanceCalls; },
      get renderCalls() { return renderCalls; },
      keyEvents, touchEvents, wheelEvents, cancelEvents,
      asyncCommits, asyncFails,
      waitForCompletion,
    },
  };
}

async function checkHostPurificationAndAsyncVfs() {
  // 1. W3C keymap, modifiers, mouse button codes, and zero KeyP hijack.
  assert.equal(host.KEY_MAP.KeyA, 65);
  assert.equal(host.KEY_MAP.KeyP, 80);
  assert.equal(host.KEY_MAP.Space, 32);
  assert.equal(host.KEY_MAP.Enter, 13);
  assert.equal(host.KEY_MAP.Escape, 27);
  assert.equal(host.KEY_MAP.ArrowUp, 38);
  assert.equal(host.KEY_MAP.F12, 123);
  assert.equal(host.KEY_MAP.ShiftLeft, 160);
  assert.equal(host.KEY_MAP.ControlRight, 163);
  assert.equal(host.resolveKeyCode({ code: 'KeyP', key: 'p' }), 80);
  assert.equal(host.resolveKeyCode({ code: 'BracketLeft', key: '[' }), host.KEY_MAP.BracketLeft);
  assert.equal(host.resolvePointerButtonCode({ button: 0 }), 256);
  assert.equal(host.resolvePointerButtonCode({ button: 2 }), 257);
  assert.equal(host.resolvePointerButtonCode({ button: 1 }), 258);
  assert.equal(host.resolvePointerButtonCode({ button: 3 }), 259);
  assert.equal(host.resolvePointerButtonCode({ button: 4 }), 260);
  assert.equal(host.resolveKeyModifiers({ shiftKey: true, ctrlKey: true, altKey: false, metaKey: true }), 0x01 | 0x02 | 0x08);
  assert.equal(host.normalizeResVfsPath('res://assets/ui/hud.rml'), 'assets/ui/hud.rml');
  assert.equal(host.normalizeResVfsPath('res://../escape'), null);
  assert.equal(host.normalizeResVfsPath('user://save.bin'), null);

  // 2. Drive startRuntime2D with mock DOM/GL/WASM to verify:
  //    - Zero FBO monkey-patch on GL context
  //    - Zero rAF JSON / snapshot / DOM writes / glGetError()
  //    - Startup + context-restore first-frame redraw gate (RenderFrame only, never AdvanceFrame)
  //    - KeyP forwarded as gameplay key (not hijacking pause), blur/keyup anti-sticky, multi-touch + wheel
  //    - PAL §4.1.1 AsyncVFS fetch + SHA-256 + memory.grow safe staging + 404/tamper/world-switch drop
  const dom = makeFakeDomAndGl();
  // First render returns 2 (backpressure), second returns 1 (presented); later restore returns 2 then 1.
  const mock = makeMockWasmModule({ renderScript: [2, 1, 2, 1], growHeapOnBeginWrite: true });
  const prev = {
    document: globalThis.document,
    window: globalThis.window,
    requestAnimationFrame: globalThis.requestAnimationFrame,
    cancelAnimationFrame: globalThis.cancelAnimationFrame,
    createNovaRuntime2D: globalThis.createNovaRuntime2D,
  };
  globalThis.document = dom.doc;
  globalThis.window = dom.win;
  globalThis.requestAnimationFrame = dom.requestAnimationFrame;
  globalThis.cancelAnimationFrame = dom.cancelAnimationFrame;
  globalThis.createNovaRuntime2D = async () => {
    dom.canvasEl.getContext('webgl2');
    return mock.mod;
  };

  const validPayload = Buffer.from('nova-async-vfs-verified-payload', 'utf8');
  const validSha = createHash('sha256').update(validPayload).digest('hex');
  const corruptPayload = Buffer.from('nova-async-vfs-CORRUPT!-payload', 'utf8');
  const testManifest = structuredClone(manifest);
  testManifest.artifacts.push(
    { path: 'subpackages/sector_ok.bin', bundleId: 'sector', sizeBytes: validPayload.length, sha256: validSha },
    { path: 'subpackages/sector_corrupt.bin', bundleId: 'sector', sizeBytes: corruptPayload.length, sha256: validSha },
    { path: 'subpackages/sector_404.bin', bundleId: 'sector', sizeBytes: 16, sha256: 'a'.repeat(64) },
    { path: 'subpackages/sector_slow.bin', bundleId: 'sector', sizeBytes: validPayload.length, sha256: validSha },
  );

  let releaseSlowFetch;
  const slowFetchStarted = new Promise(resolve => { releaseSlowFetch = resolve; });
  let resolveSlowBody;
  const mockFetch = async (url, init) => {
    const href = String(url);
    assert.equal(init.redirect, 'error');
    if (href.endsWith('sector_ok.bin')) {
      return { ok: true, status: 200, arrayBuffer: async () => validPayload.buffer.slice(validPayload.byteOffset, validPayload.byteOffset + validPayload.byteLength) };
    }
    if (href.endsWith('sector_corrupt.bin')) {
      return { ok: true, status: 200, arrayBuffer: async () => corruptPayload.buffer.slice(corruptPayload.byteOffset, corruptPayload.byteOffset + corruptPayload.byteLength) };
    }
    if (href.endsWith('sector_404.bin')) {
      return { ok: false, status: 404 };
    }
    if (href.endsWith('sector_slow.bin')) {
      releaseSlowFetch();
      return await new Promise((resolve, reject) => {
        resolveSlowBody = () => resolve({
          ok: true,
          status: 200,
          arrayBuffer: async () => validPayload.buffer.slice(validPayload.byteOffset, validPayload.byteOffset + validPayload.byteLength),
        });
        init?.signal?.addEventListener('abort', () => reject(new Error('aborted')), { once: true });
      });
    }
    return { ok: false, status: 404 };
  };

  try {
    const bootRes = await host.startRuntime2D({
      base: 'http://127.0.0.1:8080/',
      manifest: testManifest,
      bundle: { runtime2d: { width: 640, height: 384 } },
      wasmBytes: new Uint8Array([0, 97, 115, 109]),
      scriptUtf8: '',
      rmlUtf8: '<rml/>',
      rcssUtf8: '',
      zhHansUtf8: '',
      enUsUtf8: '',
      zhHantUtf8: '',
      spritePngBytes: null,
      vfxJsonUtf8: '',
      signal: new AbortController().signal,
      fetchImpl: mockFetch,
    });
    assert.equal(bootRes.ok, true);
    const api = globalThis.__novaRuntime2D;
    assert.equal(typeof dom.fakeGl.__novaFboTracker, 'undefined', 'JS FBO monkey-patch must be absent');

    // Initial render returned 2 (backpressure), so awaitingFirstFrame must STILL block input!
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    dom.emitWin('keydown', { code: 'KeyA', key: 'a', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.length, 0, 'input must stay blocked while awaiting first frame');

    // rAF tick while awaitingFirstFrame calls _nova_r2d_render() (NEVER advance_frame) and unlocks input!
    const advBefore = mock.stats.advanceCalls;
    dom.flushRaf(16);
    assert.equal(mock.stats.advanceCalls, advBefore, 'must NOT call advance_frame while awaiting first frame');
    assert.equal(api.snapshot().awaitingFirstFrame, false);

    // Steady-state rAF: ZERO snapshot/JSON, ZERO DOM writes, ZERO glGetError!
    mock.stats.resetSnapshotCalls();
    dom.resetStatusWrites();
    const glErrBefore = dom.getGlErrorCalls();
    dom.flushRaf(32);
    dom.flushRaf(48);
    assert.equal(mock.stats.advanceCalls, advBefore + 2);
    assert.equal(mock.stats.snapshotCalls, 0, 'zero snapshot JSON in rAF');
    assert.equal(dom.getStatusWrites(), 0, 'zero DOM writes in rAF');
    assert.equal(dom.getGlErrorCalls(), glErrBefore, 'zero glGetError in rAF');

    // KeyP must NOT toggle manual pause; it must forward KeyP (80) to WASM!
    dom.emitWin('keydown', { code: 'KeyP', key: 'p', shiftKey: true, preventDefault() {} });
    assert.equal(api.snapshot().paused, false, 'KeyP must not hijack pause');
    assert.equal(mock.stats.keyEvents.at(-1).code, 80);
    assert.equal(mock.stats.keyEvents.at(-1).mods, 0x01);

    // Blur clears held keys (even without keyup), then focus -> next KeyP works cleanly!
    dom.emitWin('blur', {});
    dom.emitWin('focus', {});
    dom.emitWin('keydown', { code: 'KeyP', key: 'p', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.at(-1).code, 80);
    assert.equal(mock.stats.keyEvents.at(-1).down, true);

    // True multi-touch (2 fingers + cancel finger 1) & wheel forwarding.
    dom.emitCanvas('pointerdown', { pointerId: 10, pointerType: 'touch', clientX: 100, clientY: 120, button: 0 });
    dom.emitCanvas('pointerdown', { pointerId: 11, pointerType: 'touch', clientX: 200, clientY: 140, button: 0 });
    dom.emitCanvas('pointermove', { pointerId: 11, pointerType: 'touch', clientX: 210, clientY: 150, button: 0 });
    dom.emitCanvas('pointercancel', { pointerId: 10, pointerType: 'touch', clientX: 100, clientY: 120 });
    dom.emitCanvas('pointerup', { pointerId: 11, pointerType: 'touch', clientX: 210, clientY: 150, button: 0 });
    assert.equal(mock.stats.touchEvents.length, 4, 'expected touch down(10), down(11), move(11), up(11)');
    assert.equal(mock.stats.cancelEvents.length, 1);
    assert.equal(mock.stats.cancelEvents[0].pid, 10);
    assert.equal(mock.stats.cancelEvents[0].isTouch, true);
    dom.emitCanvas('wheel', { deltaX: 1, deltaY: -2, clientX: 50, clientY: 60, preventDefault() {} });
    assert.equal(mock.stats.wheelEvents.length, 1);

    // Fail a rebuild first, then force a deferred first frame and a stale redraw.
    const originalRestore = mock.mod._nova_r2d_context_restored;
    mock.mod._nova_r2d_context_restored = () => 0;
    const lostRes = await api.triggerContextLoss();
    assert.equal(lostRes.ok, true);
    const keyCountBeforeLost = mock.stats.keyEvents.length;
    dom.emitWin('keydown', { code: 'KeyW', key: 'w', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.length, keyCountBeforeLost, 'input blocked during context loss');
    dom.canvasEl.clientWidth = 700;
    dom.emitWin('resize', {});
    const failedRebuild = await api.triggerContextRestore();
    assert.equal(failedRebuild.ok, false);
    assert.equal(failedRebuild.awaitingFirstFrame, true);
    mock.mod._nova_r2d_context_restored = originalRestore;
    const rest1 = await api.triggerContextRestore();
    assert.equal(rest1.ok, false);
    assert.equal(rest1.awaitingFirstFrame, true);
    assert.equal(dom.canvasEl.width, 700, 'resize during loss must reach the rebuilt device before redraw');
    const originalRender = mock.mod._nova_r2d_render;
    mock.mod._nova_r2d_render = () => {
      mock.mod._nova_r2d_update_surface();
      return 1;
    };
    const advancesBeforeRetry = mock.stats.advanceCalls;
    assert.equal(api.render().awaitingFirstFrame, true, 'stale success must not unlock input');
    assert.equal(api.advanceFrame(0.25).awaitingFirstFrame, true);
    assert.equal(mock.stats.advanceCalls, advancesBeforeRetry, 'explicit advance must not run during recovery');
    mock.mod._nova_r2d_render = originalRender;
    dom.emitWin('keydown', { code: 'KeyW', key: 'w', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.length, keyCountBeforeLost, 'input stays blocked until post-restore redraw succeeds');
    const rest2 = await api.triggerContextRestore();
    assert.equal(rest2.ok, true);
    assert.equal(rest2.awaitingFirstFrame, false);
    dom.emitWin('keydown', { code: 'KeyW', key: 'w', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.length, keyCountBeforeLost + 1, 'input unlocked after post-restore redraw');

    // A failed resize must leave the old canvas intact, block input and retry the identical observation.
    const originalSurface = mock.mod._nova_r2d_update_surface;
    mock.mod._nova_r2d_update_surface = () => 0;
    dom.canvasEl.clientHeight = 420;
    dom.emitWin('resize', {});
    assert.equal(dom.canvasEl.height, 384);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    assert.equal(api.feedKey(65, true), false);
    mock.mod._nova_r2d_update_surface = originalSurface;
    dom.flushRaf(64);
    assert.equal(dom.canvasEl.height, 420);
    assert.equal(mock.stats.advanceCalls, advancesBeforeRetry);
    assert.equal(api.snapshot().awaitingFirstFrame, false);

    // AsyncVFS PAL §4.1.1 Producer tests:
    // World changes cancel every unresolved digest, so wait for the three independent outcomes first.
    const completedReads = Promise.all([1, 2, 3].map(mock.stats.waitForCompletion));
    // a) Valid artifact with simulated WASM memory.grow inside begin_write -> exact bytes committed!
    assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 1, 0, 1, 0, 1, 'res://subpackages/sector_ok.bin', 0, validPayload.length), true);
    const validLoad = mock.mod._nova_r2d_load_level;
    const validRestart = mock.mod._nova_r2d_restart;
    mock.mod._nova_r2d_load_level = () => 0;
    mock.mod._nova_r2d_restart = () => 0;
    assert.throws(() => api.loadLevel(0, 'invalid'), /load_level_failed/);
    assert.throws(() => api.restart(), /restart_failed/);
    mock.mod._nova_r2d_load_level = validLoad;
    mock.mod._nova_r2d_restart = validRestart;
    // b) SHA-256 mismatch -> INCOMPATIBLE_CONTENT (2)
    assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 1, 0, 2, 0, 1, 'res://subpackages/sector_corrupt.bin', 0, corruptPayload.length), true);
    // c) 404 -> IO_ERROR (1)
    assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 1, 0, 3, 0, 1, 'res://subpackages/sector_404.bin', 0, 16), true);
    await completedReads;
    // d) Slow fetch aborted by loadLevel (world switch) -> CANCELED (3), never committed!
    const canceledRead = mock.stats.waitForCompletion(4);
    assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 1, 0, 4, 0, 1, 'res://subpackages/sector_slow.bin', 0, validPayload.length), true);
    await slowFetchStarted;
    assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 1, 0, 4, 0, 1, 'res://subpackages/sector_ok.bin', 0, validPayload.length), false,
      'duplicate ticket must not replace the original controller');
    api.loadLevel(2, 'stage_02');
    if (resolveSlowBody) resolveSlowBody();
    await canceledRead;

    assert.equal(mock.stats.asyncCommits.length, 1, 'only valid SHA-256 payload committed');
    assert.deepEqual(mock.stats.asyncCommits[0].bytes, validPayload);
    assert.ok(mock.stats.asyncFails.some(f => f.ticket?.[5] === 2 && f.err === host.ASYNC_VFS_ERR.INCOMPATIBLE_CONTENT));
    assert.ok(mock.stats.asyncFails.some(f => f.ticket?.[5] === 3 && f.err === host.ASYNC_VFS_ERR.IO_ERROR));
    assert.ok(mock.stats.asyncFails.some(f => f.ticket?.[5] === 4 && f.err === host.ASYNC_VFS_ERR.CANCELED));
    const tooLarge = mock.stats.waitForCompletion(5);
    const failuresBeforeSubmit = mock.stats.asyncFails.length;
    assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 2, 0, 5, 0, 1, 'res://subpackages/sector_ok.bin', 0, 1), true);
    assert.equal(mock.stats.asyncFails.length, failuresBeforeSubmit, 'validation callbacks must not re-enter WASM submit');
    await tooLarge;
    assert.equal(mock.stats.asyncFails.at(-1).err, host.ASYNC_VFS_ERR.OUT_OF_CAPACITY);
    assert.equal(mock.stats.asyncCommits.length, 1);

    // TD-018: a spontaneous browser restore only fires once. No test API drives retry.
    const lose = () => {
      dom.setGlLost(true);
      dom.emitCanvas('webglcontextlost', { preventDefault() {} });
    };
    const restore = () => {
      dom.setGlLost(false);
      dom.emitCanvas('webglcontextrestored');
    };
    const button = (expectedReason = 'context_restore_failed') => {
      assert.equal(dom.statusEl.dataset.reason, expectedReason);
      assert.equal(dom.statusEl.hidden, false);
      const b = dom.statusEl.button;
      assert.ok(b, 'TD-018 requires a visible retry control');
      assert.equal(b.id, 'nova-retry');
      assert.equal(b.type, 'button');
      assert.match(b.textContent, /retry/i);
      assert.equal(b.style.pointerEvents, 'auto');
      assert.ok(!b.disabled);
      return b;
    };
    let attempts = 0;
    const before = mock.stats.advanceCalls;
    const gen = mock.mod._nova_r2d_device_generation();
    mock.mod._nova_r2d_context_restored = () => { ++attempts; return 0; };
    lose();
    // While GL is still genuinely lost, host retryContextRecovery must refuse cleanly.
    const whileLost = api.retryContextRecovery();
    assert.equal(whileLost.ok, false);
    assert.equal(whileLost.reason, 'context_still_lost');
    assert.equal(attempts, 0);
    restore();
    // First failure: clear error, retry button offered, not yet persistent.
    assert.equal(dom.statusEl.dataset.recoveryFailures, '1');
    assert.equal(dom.statusEl.dataset.recoveryPersistent, 'false');
    assert.equal(dom.statusEl.reloadButton, null);
    assert.equal(api.contextRecoveryState().deviceRebuildPending, true);
    assert.equal(api.contextRecoveryState().consecutiveRecoveryFailures, 1);
    assert.equal(api.contextRecoveryState().persistentFailure, false);
    assert.equal(api.contextRecoveryState().retryAvailable, true);
    const stale = button().onclick;
    restore();
    assert.equal(attempts, 1, 'late restore must not retry');
    stale();
    stale();
    assert.equal(attempts, 2, 'a detached button must not retry twice');
    assert.equal(mock.mod._nova_r2d_device_generation(), gen);
    // Persistent failure (2nd consecutive failure): explicit persistent banner + reachable reload fallback.
    assert.equal(dom.statusEl.dataset.recoveryFailures, '2');
    assert.equal(dom.statusEl.dataset.recoveryPersistent, 'true');
    assert.match(dom.statusEl.textContent, /Persistent Restore Failure/i);
    assert.match(dom.statusEl.textContent, /attempt 2/i);
    assert.equal(api.contextRecoveryState().persistentFailure, true);
    const persistentReload = dom.statusEl.reloadButton;
    assert.ok(persistentReload, 'persistent failure must expose reachable reload fallback');
    assert.equal(persistentReload.id, 'nova-reload');
    assert.equal(persistentReload.type, 'button');
    assert.equal(persistentReload.style.pointerEvents, 'auto');
    assert.ok(!persistentReload.disabled);
    const staleReloadClick = persistentReload.onclick;
    const oldGeneration = button().onclick;
    lose();
    assert.equal(dom.statusEl.reloadButton, null, 'new context loss clears old reload fallback');
    const prevLocation = globalThis.location;
    let reloadCalls = 0;
    globalThis.location = { reload() { ++reloadCalls; } };
    try {
      staleReloadClick();
      assert.equal(reloadCalls, 0, 'stale reload callback must be ignored');
    } finally {
      globalThis.location = prevLocation;
    }
    restore();
    oldGeneration();
    assert.equal(attempts, 3, 'old retry must not run on a new loss');
    assert.equal(api.feedKey(65, true), false);
    dom.flushRaf(92);
    assert.equal(mock.stats.advanceCalls, before);

    let busy = true;
    mock.mod._nova_r2d_render = () => busy ? 2 : 1;
    mock.mod._nova_r2d_context_restored = () => { ++attempts; return originalRestore(); };
    const retry = button();
    const activation = { code: 'Enter', key: 'Enter', target: retry };
    dom.emitWin('keydown', activation);
    retry.onclick();
    assert.equal(dom.statusEl.button, null);
    assert.equal(dom.statusEl.dataset.reason, 'context_redrawing');
    assert.equal(dom.doc.activeElement, dom.canvasEl, 'canvas regains focus after keyboard retry activation');
    restore();
    assert.equal(attempts, 4);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    assert.equal(mock.mod._nova_r2d_device_generation(), gen + 1);
    const pointer = { pointerId: 1, pointerType: 'mouse', button: 0, clientX: 80, clientY: 120 };
    const clicks = [];
    mock.mod._nova_r2d_feed_pointer_button = (code, down) => { clicks.push(down); return 1; };
    dom.emitCanvas('pointerdown', pointer);
    dom.emitCanvas('pointerup', pointer);
    assert.deepEqual(clicks, []);
    dom.flushRaf(108);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    busy = false;
    dom.flushRaf(124);
    assert.equal(api.snapshot().awaitingFirstFrame, false);
    assert.equal(mock.stats.advanceCalls, before);
    assert.equal(dom.statusEl.hidden, true);
    assert.equal(dom.statusEl.dataset.recoveryFailures, undefined);
    assert.equal(api.contextRecoveryState().consecutiveRecoveryFailures, 0);
    assert.equal(api.contextRecoveryState().persistentFailure, false);
    const keys = mock.stats.keyEvents.length;
    dom.emitWin('keyup', { code: 'Enter', key: 'Enter' });
    assert.equal(mock.stats.keyEvents.length, keys, 'retry key release does not reach gameplay');
    dom.emitCanvas('pointerdown', pointer);
    dom.emitCanvas('pointerup', pointer);
    assert.deepEqual(clicks, [1, 0], 'first post-recovery input forwarded once');
    restore();
    assert.equal(attempts, 4, 'stale event after recovery must be ignored');
    assert.equal(api.retryContextRecovery().alreadyRecovered, true);

    // TD-018: keyboard activation followed by blur (missed keyup) must NOT leave Enter stuck on next press.
    mock.mod._nova_r2d_context_restored = () => { ++attempts; return 0; };
    lose();
    restore();
    mock.mod._nova_r2d_context_restored = () => { ++attempts; return originalRestore(); };
    mock.mod._nova_r2d_render = () => 1;
    const retryForBlur = button();
    dom.emitWin('keydown', { code: 'Enter', key: 'Enter', target: retryForBlur });
    retryForBlur.onclick();
    dom.emitWin('blur', {});
    dom.emitWin('focus', {});
    const keysBeforeEnter = mock.stats.keyEvents.length;
    dom.emitWin('keydown', { code: 'Enter', key: 'Enter', preventDefault() {} });
    dom.emitWin('keyup', { code: 'Enter', key: 'Enter' });
    assert.equal(mock.stats.keyEvents.length, keysBeforeEnter + 2, 'blur clears retryKey so next Enter keyup is not swallowed');

    // TD-018: post-restore first-frame redraw failure (render returns 0) surfaces error + retry + persistent reload,
    // does NOT spin render/advance in rAF, and recovers cleanly on retry without advancing committed steps.
    let renderAttempts = 0;
    let renderOk = false;
    mock.mod._nova_r2d_render = () => { ++renderAttempts; return renderOk ? 1 : 0; };
    mock.mod._nova_r2d_context_restored = () => { ++attempts; return originalRestore(); };
    lose();
    restore();
    assert.equal(dom.statusEl.dataset.reason, 'context_redraw_failed');
    assert.equal(dom.statusEl.dataset.recoveryFailures, '1');
    assert.equal(api.contextRecoveryState().firstFrameRedrawFailed, true);
    assert.equal(api.snapshot().awaitingFirstFrame, true);
    const rendersAfterFirstFail = renderAttempts;
    dom.flushRaf(140);
    assert.equal(renderAttempts, rendersAfterFirstFail, 'rAF must not spin render while awaiting user redraw retry');
    assert.equal(mock.stats.advanceCalls, before);
    assert.equal(api.feedKey(65, true), false);
    // Second redraw failure via #nova-retry -> persistent redraw failure with reload fallback.
    button('context_redraw_failed').onclick();
    assert.equal(dom.statusEl.dataset.reason, 'context_redraw_failed');
    assert.equal(dom.statusEl.dataset.recoveryPersistent, 'true');
    assert.match(dom.statusEl.textContent, /Persistent Redraw Failure/i);
    assert.ok(dom.statusEl.reloadButton, 'persistent redraw failure exposes reload fallback');
    // Third redraw attempt via host retryContextRecovery succeeds.
    renderOk = true;
    const hostRedraw = api.retryContextRecovery();
    assert.equal(hostRedraw.ok, true);
    assert.equal(hostRedraw.firstFrameDrawn, true);
    assert.equal(dom.statusEl.hidden, true);
    assert.equal(dom.statusEl.button, null);
    assert.equal(dom.statusEl.reloadButton, null);
    assert.equal(api.contextRecoveryState().firstFrameRedrawFailed, false);
    assert.equal(mock.stats.advanceCalls, before);
    mock.mod._nova_r2d_render = originalRender;

    // TD-018: shutdown cancels pending controls and rejects host retryContextRecovery.
    mock.mod._nova_r2d_context_restored = () => { ++attempts; return 0; };
    lose();
    restore();
    const afterExit = button().onclick;
    api.shutdown();
    delete globalThis.__novaRuntime2D;
    assert.equal(dom.statusEl.button, null);
    assert.equal(dom.statusEl.reloadButton, null);
    afterExit();
    assert.equal(api.retryContextRecovery().reason, 'shutdown');
    assert.equal(attempts, 8, 'shutdown cancels pending controls');

  } finally {
    globalThis.__novaRuntime2D?.shutdown();
    globalThis.document = prev.document;
    globalThis.window = prev.window;
    globalThis.requestAnimationFrame = prev.requestAnimationFrame;
    globalThis.cancelAnimationFrame = prev.cancelAnimationFrame;
    globalThis.createNovaRuntime2D = prev.createNovaRuntime2D;
    delete globalThis.__novaRuntime2D;
  }
}

async function check() {
  checkStandaloneLinearMemory();
  assert.equal(host.verifyCapabilityAgreement(manifest).ok, true);
  const dynamic = host.tryLoadDynamicScript(manifest, 'hot_b.das');
  assert.equal(dynamic.loaded, false);
  assert.equal(dynamic.reason, config.webScriptProfile === 'nano-aot'
    ? 'dynamic_script_refused_by_nano_aot_profile' : 'use_window_novaRuntime2D_tryReload');
  async function expectFailure(reason) {
    const status = await host.bootWebHost(base);
    assert.equal(status.ok, false);
    assert.equal(status.reason, reason);
  }
  function changeManifest(update) {
    const changed = structuredClone(manifest);
    update(changed);
    fs.writeFileSync(manifestPath, JSON.stringify(changed));
  }
  await expectFailure('runtime_unavailable');
  fs.writeFileSync(manifestPath, '{');
  await expectFailure('invalid_manifest');
  changeManifest(m => m.buildId += 'x');
  await expectFailure('build_mismatch');
  changeManifest(m => m.gameId += 'x');
  await expectFailure('build_mismatch');
  changeManifest(m => m.runtimeMode = 'invalid');
  await expectFailure('runtime_mode_mismatch');
  if (config.apiSchemaSha256) {
    changeManifest(m => { delete m.apiSchemaSha256; });
    await expectFailure('api_schema_mismatch');
  }
  changeManifest(m => m.artifacts.find(a => a.path === config.uiRmlPath).sha256 = '0'.repeat(64));
  await expectFailure('asset_manifest_mismatch');
  changeManifest(m => m.capabilityTable.dynamicScriptAllowed = String(config.dynamicScriptAllowed));
  await expectFailure('dynamic_script_capability_mismatch');
  changeManifest(m => m.capabilityTable.programRepresentation = 'DataOnly');
  await expectFailure('program_representation_mismatch');
  changeManifest(m => m.capabilityTable.jitAllowed = true);
  await expectFailure('platform_capability_mismatch');
  changeManifest(m => m.artifacts.push(m.artifacts.find(a => a.path === config.uiRmlPath)));
  await expectFailure('invalid_artifact_record');
  changeManifest(m => m.subpackages.bootstrap.root = 'other.pak');
  await expectFailure('bootstrap_manifest_mismatch');
  fs.writeFileSync(manifestPath, manifestBytes);
  fs.writeFileSync(packPath, Buffer.alloc(pack.length));
  await expectFailure('hash_mismatch');
  fs.writeFileSync(packPath, pack);
  if (hasWasm) {
    fs.writeFileSync(wasmPath, wasm.subarray(1));
    await expectFailure('size_mismatch');
    fs.writeFileSync(wasmPath, Buffer.alloc(wasm.length));
    await expectFailure('hash_mismatch');
    changeManifest(m => m.artifacts.find(a => a.path === config.wasmModule).sha256 =
      createHash('sha256').update(Buffer.alloc(wasm.length)).digest('hex'));
    await expectFailure('invalid_wasm');
    fs.writeFileSync(manifestPath, manifestBytes);
    fs.writeFileSync(wasmPath, wasm);
  } else {
    assert.equal(manifest.artifacts.some(a => a.path === config.wasmModule), false,
      'template package must not ship fake wasm stub');
  }
  await expectFailure('runtime_unavailable');
  await checkHostPurificationAndAsyncVfs();
  console.log(config.profile, 'Web package integrity, host purification, and AsyncVFS checks passed');
}

check().catch(error => { console.error(error); process.exitCode = 1; });
