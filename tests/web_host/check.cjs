'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { createHash } = require('node:crypto');
const [out, base] = process.argv.slice(2);
const vm = require('node:vm');
const standaloneMode = !out;
function loadTemplateHost() {
  const tmplPath = path.resolve(__dirname, '../../templates/web/runtime2d_host.js.tmpl');
  const src = fs.readFileSync(tmplPath, 'utf8')
    .replace(/\{\{DYNAMIC_SCRIPT_ALLOWED\}\}/g, 'false')
    .replace(/\{\{PRESENTATION_SPINE_ENABLED\}\}/g, '0')
    .replace(/\{\{PRESENTATION_SPINE_REQUIRED\}\}/g, '0')
    .replace(/\{\{PRESENTATION_SPINE_OFFICIAL\}\}/g, '0')
    .replace(/\{\{SIMULATION_MODE\}\}/g, 'script-driven')
    .replace(/\{\{GAME_ID\}\}/g, 'web_host_probe')
    .replace(/\{\{BUILD_ID\}\}/g, 'nova-standalone-check')
    .replace(/\{\{PROJECT_NAME\}\}/g, 'WebHostProbe')
    .replace(/\{\{PROFILE\}\}/g, 'release-2d-web-static')
    .replace(/\{\{TARGET\}\}/g, 'web')
    .replace(/\{\{WEB_SCRIPT_PROFILE\}\}/g, 'nano-aot')
    .replace(/\{\{API_SCHEMA_SHA256\}\}/g, '')
    .replace(/\{\{PROJECT_INPUT_MAP_SHA256\}\}/g, '')
    .replace(/\{\{SCRIPT_LEVEL_ASSETS_SHA256\}\}/g, '')
    .replace(/\{\{[A-Z0-9_]+\}\}/g, '');
  const modObj = { exports: {} };
  const wrapper = vm.runInThisContext(`(function(module, exports, require) {\n${src}\n})`, { filename: tmplPath });
  wrapper(modObj, modObj.exports, require);
  return modObj.exports;
}
const host = standaloneMode ? loadTemplateHost() : require(path.join(out, 'nova_web_host.js'));
const config = host.NOVA_WEB_HOST_CONFIG;
const manifestPath = standaloneMode ? null : path.join(out, 'build-manifest.json');
const manifestBytes = standaloneMode ? null : fs.readFileSync(manifestPath);
const manifest = standaloneMode ? {
  gameId: config.gameId,
  buildId: config.buildId,
  runtimeMode: 'runtime-2d',
  apiSchemaSha256: config.apiSchemaSha256,
  artifacts: [],
  subpackages: { bootstrap: { root: 'content/bootstrap.pak', dependencies: [] } },
} : JSON.parse(manifestBytes);
const wasmPath = standaloneMode ? null : path.join(out, config.wasmModule);
const hasWasm = !standaloneMode && fs.existsSync(wasmPath);
const wasm = hasWasm ? fs.readFileSync(wasmPath) : null;
const packPath = standaloneMode ? null : path.join(out, 'content/bootstrap.pak');
const pack = standaloneMode ? Buffer.from(JSON.stringify({ runtime2d: {} })) : fs.readFileSync(packPath);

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
  function growHeap() {
    // Replace the heap view as WebAssembly.Memory.grow does.
    const next = new Uint8Array(heapBuf.byteLength * 2);
    next.set(heapU8);
    heapBuf = next.buffer;
    heapU8 = next;
  }
  let bump = 1024;
  let lastError = '';
  let snapshotCalls = 0;
  let advanceCalls = 0;
  let renderCalls = 0;
  let devGen = 1;
  let surfVer = 1;
  let paused = false;
  let contextLost = false;
  const knownThemes = new Set(['default', 'dark', 'nova-dark', 'high_contrast']);
  let activeUiTheme = 'default';
  let uiThemeGeneration = 1;
  const knownRichTextTargets = new Set(['hud:rich_msg', 'rich_preview:rich_msg']);
  const richTextWrites = [];
  const chatLogs = new Map();
  const batchStatsState = {
    totalBatches: 12,
    mergedDrawCalls: 48,
    breaksByTexture: 4,
    breaksByPipeline: 2,
    breaksByBlend: 1,
    breaksByScissorClip: 3,
    breaksByMaterialParams: 1,
    breaksByCapacity: 0,
    breaksByOther: 1,
  };
  const worldYSortState = {
    enabled: false,
    minY: 0,
    maxY: 0,
    invertY: false,
  };
  const escapeRml = s => String(s || '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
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
    _nova_r2d_verify_runtime_abi: (game, build, schema) => {
      assert.equal(readStr(game), config.gameId);
      assert.equal(readStr(build), config.buildId);
      assert.equal(readStr(schema), config.apiSchemaSha256);
      return 1;
    },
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
      if (growHeapOnBeginWrite) growHeap();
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
    _nova_r2d_switch_ui_theme: ptr => {
      const next = readStr(ptr);
      if (!knownThemes.has(next)) {
        lastError = 'ui_theme: unknown theme ' + next;
        return 0;
      }
      activeUiTheme = next;
      ++uiThemeGeneration;
      lastError = '';
      return 1;
    },
    _nova_r2d_active_ui_theme: () => allocStr(activeUiTheme),
    _nova_r2d_ui_rich_text_set: (winPtr, elemPtr, markupPtr) => {
      const winId = readStr(winPtr);
      const elemId = readStr(elemPtr);
      const markup = readStr(markupPtr);
      if (!knownRichTextTargets.has(`${winId}:${elemId}`)) {
        lastError = `ui_rich_text: target not found ${winId}:${elemId}`;
        return 0;
      }
      richTextWrites.push({ winId, elemId, raw: markup, sanitizedRml: escapeRml(markup) });
      lastError = '';
      return 1;
    },
    _nova_r2d_chat_create: (chatIdPtr, maxMessages, poolCapacity) => {
      const chatId = readStr(chatIdPtr);
      if (!chatId || maxMessages < 1 || maxMessages > 4096 || poolCapacity < 1 || poolCapacity > 64) {
        lastError = 'chat_log: invalid create args';
        return 0;
      }
      if (chatLogs.has(chatId)) {
        lastError = 'chat_log: duplicate chatId';
        return 0;
      }
      chatLogs.set(chatId, {
        chatId,
        maxMessages,
        poolCapacity,
        messages: [],
        totalPushed: 0,
        evictedCount: 0,
        unreadCount: 0,
        pinnedToBottom: true,
      });
      lastError = '';
      return 1;
    },
    _nova_r2d_chat_push: (chatIdPtr, channelMask, senderPtr, markupPtr) => {
      const chatId = readStr(chatIdPtr);
      const sender = readStr(senderPtr);
      const markup = readStr(markupPtr);
      const slot = chatLogs.get(chatId);
      if (!slot) {
        lastError = 'chat_log: unknown chatId';
        return 0;
      }
      if ((channelMask >>> 0) === 0 || !markup) {
        lastError = 'chat_log: invalid push args';
        return 0;
      }
      if (slot.messages.length >= slot.maxMessages) {
        slot.messages.shift();
        ++slot.evictedCount;
      }
      slot.messages.push({ channelMask: channelMask >>> 0, sender, raw: markup, sanitized: escapeRml(markup) });
      ++slot.totalPushed;
      if (!slot.pinnedToBottom) ++slot.unreadCount;
      lastError = '';
      return 1;
    },
    _nova_r2d_chat_stats_json: chatIdPtr => {
      const chatId = readStr(chatIdPtr);
      const slot = chatLogs.get(chatId);
      if (!slot) {
        return allocStr(JSON.stringify({
          found: false,
          chatId,
          totalMessages: 0,
          visibleCount: 0,
          unreadCount: 0,
          pinnedToBottom: false,
        }));
      }
      const visibleCount = Math.min(slot.messages.length, slot.poolCapacity);
      return allocStr(JSON.stringify({
        found: true,
        chatId: slot.chatId,
        totalMessages: slot.messages.length,
        visibleCount,
        unreadCount: slot.unreadCount,
        pinnedToBottom: slot.pinnedToBottom,
        totalPushed: slot.totalPushed,
        evictedCount: slot.evictedCount,
        filteredMessages: slot.messages.length,
        poolCapacity: slot.poolCapacity,
        activeSlots: visibleCount,
      }));
    },
    _nova_r2d_batch_stats_json: () => {
      const totalBreaks = batchStatsState.breaksByTexture + batchStatsState.breaksByPipeline +
        batchStatsState.breaksByBlend + batchStatsState.breaksByScissorClip +
        batchStatsState.breaksByMaterialParams + batchStatsState.breaksByCapacity +
        batchStatsState.breaksByOther;
      return allocStr(JSON.stringify({ ...batchStatsState, totalBreaks }));
    },
    _nova_r2d_set_world_ysort: (minY, maxY, invertY) => {
      if (!Number.isFinite(minY) || !Number.isFinite(maxY) || !(minY < maxY)) {
        lastError = 'world_ysort: invalid range';
        return 0;
      }
      worldYSortState.enabled = true;
      worldYSortState.minY = minY;
      worldYSortState.maxY = maxY;
      worldYSortState.invertY = Boolean(invertY);
      lastError = '';
      return 1;
    },
    _nova_r2d_clear_world_ysort: () => {
      worldYSortState.enabled = false;
      worldYSortState.minY = 0;
      worldYSortState.maxY = 0;
      worldYSortState.invertY = false;
      lastError = '';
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
        activeUiTheme,
        uiTheme: { activeTheme: activeUiTheme, themeGeneration: uiThemeGeneration },
        webgl2: { isWebGL2: true, contextLost, deviceGeneration: devGen, glError: 0 },
      }));
    },
  };
  return {
    mod, growHeap,
    stats: {
      get snapshotCalls() { return snapshotCalls; },
      resetSnapshotCalls() { snapshotCalls = 0; },
      get advanceCalls() { return advanceCalls; },
      get renderCalls() { return renderCalls; },
      keyEvents, touchEvents, wheelEvents, cancelEvents,
      asyncCommits, asyncFails,
      richTextWrites, chatLogs,
      batchStatsState, worldYSortState,
      waitForCompletion,
    },
  };
}

async function checkProjectAtlasTiles(options) {
  // Exercise the shipped parser with a digest-checked manifest, without extra exports.
  const source = fs.readFileSync(path.join(out, 'nova_web_host.js'), 'utf8');
  const png = Uint8Array.of(137, 80, 78, 71);
  let body;
  const read = new Function('fetch', source + '\nreturn readProjectAtlas;')(async () => new Response(body));
  function entry(name, data) {
    return { path: 'content/' + name, bundleId: 'bootstrap', sizeBytes: data.length,
      sha256: createHash('sha256').update(data).digest('hex') };
  }
  const image = entry('sprite.png', png);
  function parse(...tables) {
    const textures = tables.map((tiles, i) =>
      ({ textureAssetId: 100 + i, width: 8, height: 4, path: 'sprite.png', tiles }));
    body = Buffer.from(JSON.stringify({ schemaVersion: 1, textures }).replace('"overflow"', '1e999'));
    const json = entry('atlas.json', body);
    return read(options.base, { artifacts: [json, image] }, {
      runtime2d: { atlasManifestJson: 'atlas.json' },
      deliveryAssets: { 'json:atlas.json': json, 'png:sprite.png': image },
    });
  }
  const rect = { index: 0, x: 4, y: 1, w: 4, h: 3 };
  const uv = { ...rect, u0: 0.500001, v0: 0.25, u1: 1, v1: 1 };
  const sparse = { index: 0xffffffff, x: 0, y: 0, w: 1, h: 2 };
  const full = Array.from({ length: 4096 }, (_, i) => ({ ...rect, index: 4095 - i }));
  for (const tiles of [
    null, {}, [null], [rect, sparse, rect], [...full, sparse],
    ...[{ index: -1 }, { index: 2 ** 32 }, { index: 1.5 }, { index: true }, { index: '0' },
      { x: -1 }, { y: -1 }, { x: false }, { w: 3.5 }, { w: 0 }, { h: 0 }, { h: -1 },
      { x: 5 }, { y: 2 }, { w: 2 ** 32 }, { u0: 0.5 }, { ...uv, v0: undefined },
      { ...uv, u0: 0.5000011 }, { ...uv, u1: 1.0000001 }, { ...uv, u1: true },
      { ...uv, v0: 'overflow' }, { ...uv, v1: '1' }].map(change => [{ ...rect, ...change }]),
  ]) {
    await assert.rejects(parse([sparse], tiles), { reason: 'invalid_project_atlas_tile' });
  }
  const projectAtlas = await parse(undefined, [], [sparse, uv], full);
  const previous = globalThis.createNovaRuntime2D;
  try {
    for (const fault of ['oom', 'range', 'init']) {
      const { mod, growHeap } = makeMockWasmModule();
      globalThis.createNovaRuntime2D = async () => mod;
      const allocations = new Set(), malloc = mod._malloc;
      let tileCopies = 0, initCalls = 0;
      mod._malloc = n => {
        if (n === 4096 * 20) {
          ++tileCopies;
          if (fault === 'oom') return 0;
          growHeap();
        }
        const ptr = n === 4096 * 20 && fault === 'range' ? mod.HEAPU8.length - 1 : malloc(n);
        allocations.add(ptr);
        return ptr;
      };
      mod._free = ptr => assert.ok(allocations.delete(ptr), 'unexpected or repeated free');
      mod._nova_r2d_init = () => {
        ++initCalls;
        const rows = mod.novaProjectTextures;
        assert.deepEqual(rows.map(row => row.length), [9, 9, 12, 12]);
        assert.equal(new Set(rows.map(row => row[5])).size, 1, 'shared PNG was copied again');
        const words = i => {
          const [slot, ptr, count] = rows[i].slice(9);
          assert.equal(slot, 0);
          assert.ok(allocations.has(ptr));
          const data = new DataView(mod.HEAPU8.buffer, ptr, count * 20);
          return Array.from({ length: 5 * count }, (_, j) => data.getUint32(4 * j, true));
        };
        assert.deepEqual(words(2), [0, 4, 1, 4, 3, 0xffffffff, 0, 0, 1, 2]);
        assert.deepEqual(words(3), full.slice().reverse().flatMap(t => [t.index, 4, 1, 4, 3]));
        return 0; // Failed Initialize must also release the complete borrowed table.
      };
      const result = await host.startRuntime2D({ ...options, projectAtlas,
        spritePngArt: image, spritePngBytes: png });
      assert.equal(result.reason, fault === 'init' ? 'game_init_failed' : 'wasm_oom');
      assert.equal(tileCopies, 1);
      assert.equal(initCalls, fault === 'init' ? 1 : 0);
      assert.equal(mod.novaProjectTextures, undefined);
      assert.equal(allocations.size, 0);
    }
  } finally {
    globalThis.createNovaRuntime2D = previous;
  }
}

async function checkHostPurificationAndAsyncVfs() {
  const inputMapHash = 'a'.repeat(64);
  const mapPath = 'assets/input/bindings.json';
  const runtime2d = { actionMapJson: mapPath, actionMapSha256: inputMapHash };
  const sources = { [mapPath]: inputMapHash };
  assert.equal(host.matchesProjectInputMap('', { runtime2d: {} }), true);
  assert.equal(host.matchesProjectInputMap(inputMapHash, { runtime2d, sources }), true);
  assert.equal(host.matchesProjectInputMap('', { runtime2d, sources }), false);
  assert.equal(host.matchesProjectInputMap(inputMapHash, { runtime2d: {}, sources }), false);
  assert.equal(host.matchesProjectInputMap(inputMapHash, { runtime2d }), false);
  assert.equal(host.matchesProjectInputMap(inputMapHash, { runtime2d, sources: { [mapPath]: 'b'.repeat(64) } }), false);
  assert.equal(host.matchesProjectInputMap(inputMapHash, { runtime2d: { ...runtime2d, actionMapSha256: 'c'.repeat(64) }, sources }), false);
  assert.equal(host.matchesProjectInputMap(inputMapHash, { runtime2d: { ...runtime2d, actionMapJson: '../bad' }, sources: { '../bad': inputMapHash } }), false);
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
  assert.equal(host.resolvePointerButtonCode({ button: -1 }), 0);
  assert.equal(host.resolvePointerButtonCode({}), 0);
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
  // Busy and no output must both defer readiness. Later restore returns 2 then 1.
  const mock = makeMockWasmModule({ renderScript: [2, 3, 1, 2, 1], growHeapOnBeginWrite: true });
  const prev = {
    ResizeObserver: globalThis.ResizeObserver,
    document: globalThis.document,
    window: globalThis.window,
    requestAnimationFrame: globalThis.requestAnimationFrame,
    cancelAnimationFrame: globalThis.cancelAnimationFrame,
    createNovaRuntime2D: globalThis.createNovaRuntime2D,
  };
  let onResize;
  globalThis.ResizeObserver = class {
    constructor(callback) { onResize = callback; }
    observe() {}
    disconnect() {}
  };
  globalThis.document = dom.doc;
  globalThis.window = dom.win;
  let scheduled;
  const firstRaf = new Promise(resolve => { scheduled = resolve; });
  globalThis.requestAnimationFrame = cb => {
    scheduled();
    return dom.requestAnimationFrame(cb);
  };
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

  const levelConfig = JSON.parse(pack).runtime2d;
  const scriptLevel = levelConfig.scriptLevelAssets?.at(-1);
  const levelFetches = [], levelFiles = new Map();
  let levelFault;
  if (scriptLevel) {
    assert.equal(config.scriptLevelAssetsSha256, levelConfig.scriptLevelAssetsSha256);
    for (const item of testManifest.artifacts) {
      if (item.path === scriptLevel.path || item.path.startsWith('subpackages/') && item.path.endsWith('.pak')) {
        levelFiles.set(item.path, fs.readFileSync(path.join(out, item.path)));
      }
    }
  }
  let releaseSlowFetch;
  const slowFetchStarted = new Promise(resolve => { releaseSlowFetch = resolve; });
  let resolveSlowBody;
  const mockFetch = async (url, init) => {
    const href = String(url);
    assert.equal(init.redirect, 'error');
    const key = url.pathname.slice(1);
    if (levelFiles.has(key)) {
      levelFetches.push(key);
      const data = Buffer.from(levelFiles.get(key));
      if (levelFault?.path === key) {
        if (levelFault.hang) {
          levelFault.started(init.signal);
          await levelFault.hang;
        }
        if (levelFault.missing) return new Response(null, { status: 404 });
        if (levelFault.corrupt) data[0] ^= 1;
        if (levelFault.overflow) return new Response(Buffer.concat([data, Buffer.of(1)]));
      }
      return new Response(data);
    }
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
    if (scriptLevel) {
      const reject = async (manifest, config) => {
        const result = await host.startRuntime2D({ manifest, bundle: { runtime2d: config } });
        assert.equal(result.reason, 'script_level_assets_mismatch');
      };
      const changed = structuredClone(levelConfig);
      changed.scriptLevelAssets.at(-1).levelId += 1;
      await reject(testManifest, changed);
      await reject(testManifest, {});
      const cyclic = structuredClone(testManifest);
      cyclic.subpackages[scriptLevel.subpackage].dependencies.push(scriptLevel.subpackage);
      await reject(cyclic, levelConfig);
      assert.equal(levelFetches.length, 0);
    }
    const options = {
      base: 'http://127.0.0.1:8080/',
      manifest: testManifest,
      bundle: { runtime2d: { width: 640, height: 384, scriptLevelAssets: levelConfig.scriptLevelAssets,
        scriptLevelAssetsSha256: levelConfig.scriptLevelAssetsSha256 } },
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
    };
    if (!standaloneMode) await checkProjectAtlasTiles(options);
    const boot = host.startRuntime2D(options);
    assert.equal(await Promise.race([firstRaf.then(() => true), boot.then(() => false)]), true);
    assert.equal(typeof dom.fakeGl.__novaFboTracker, 'undefined', 'JS FBO monkey-patch must be absent');

    // Initial render returned 2 (backpressure), so awaitingFirstFrame must STILL block input!
    assert.equal(globalThis.__novaRuntime2D, undefined);
    dom.emitWin('keydown', { code: 'KeyA', key: 'a', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.length, 0, 'input must stay blocked while awaiting first frame');

    // rAF tick while awaitingFirstFrame calls _nova_r2d_render() (NEVER advance_frame) and unlocks input!
    const advBefore = mock.stats.advanceCalls;
    dom.flushRaf(8);
    assert.equal(globalThis.__novaRuntime2D, undefined);
    dom.emitWin('keydown', { code: 'KeyA', key: 'a', preventDefault() {} });
    assert.equal(mock.stats.keyEvents.length, 0);
    dom.flushRaf(16);
    const bootRes = await boot;
    assert.equal(bootRes.ok, true);
    assert.equal(bootRes.reason, 'playing');
    assert.equal(bootRes.snapshot.frameResultCode, 1);
    assert.equal(bootRes.snapshot.awaitingFirstFrame, false);
    const api = globalThis.__novaRuntime2D;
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

    // Runtime UI theme switch & snapshot reflection (Wave 3)
    assert.equal(api.activeUiTheme(), 'default');
    assert.equal(api.snapshot().activeUiTheme, 'default');
    assert.equal(api.snapshot().uiTheme.activeTheme, 'default');
    const swDark = api.switchUiTheme('dark');
    assert.equal(swDark.ok, true);
    assert.equal(swDark.activeTheme, 'dark');
    assert.equal(swDark.snapshot.activeUiTheme, 'dark');
    assert.equal(swDark.snapshot.uiTheme.activeTheme, 'dark');
    assert.equal(swDark.snapshot.uiTheme.themeGeneration, 2);
    const swHc = api.switchUiTheme('high_contrast');
    assert.equal(swHc.ok, true);
    assert.equal(swHc.activeTheme, 'high_contrast');
    assert.equal(api.snapshot().uiTheme.themeGeneration, 3);
    const swInvalid = api.switchUiTheme('../bad');
    assert.equal(swInvalid.ok, false);
    assert.equal(swInvalid.reason, 'invalid_theme_id');
    assert.equal(api.activeUiTheme(), 'high_contrast');
    const swUnknown = api.switchUiTheme('nonexistent_theme');
    assert.equal(swUnknown.ok, false);
    assert.equal(api.activeUiTheme(), 'high_contrast');
    assert.equal(api.snapshot().activeUiTheme, 'high_contrast');
    assert.equal(api.snapshot().uiTheme.themeGeneration, 3);

    // Wave 7: Safe Rich-Text & Virtualized Chat Log Bridge
    const rtOk = api.setRichText('hud', 'rich_msg', '[b]Quest[/b]: <script>alert(1)</script><button id="evil">X</button>');
    assert.equal(rtOk.ok, true);
    assert.equal(rtOk.lastError, '');
    assert.equal(mock.stats.richTextWrites.length, 1);
    assert.equal(mock.stats.richTextWrites[0].sanitizedRml.includes('<script>'), false,
      'raw HTML/RML tags must never pass unescaped');
    assert.equal(mock.stats.richTextWrites[0].sanitizedRml.includes('&lt;script&gt;'), true);
    assert.equal(api.setRichText('../bad', 'rich_msg', '[b]No[/b]').reason, 'invalid_rich_text_args');
    assert.equal(api.setRichText('hud', '', '[b]No[/b]').reason, 'invalid_rich_text_args');
    assert.equal(api.setRichText('hud', 'rich_msg', 'bad\0nul').reason, 'invalid_rich_text_args');
    assert.equal(api.setRichText('hud', 'rich_msg', 'x'.repeat(16385)).reason, 'invalid_rich_text_args');
    assert.equal(api.setRichText('missing_win', 'rich_msg', '[b]Hi[/b]').ok, false);
    assert.equal(mock.stats.richTextWrites.length, 1, 'invalid rich-text calls must not mutate mock state');

    assert.equal(api.createChatLog('../evil', 16, 8).reason, 'invalid_chat_create_args');
    assert.equal(api.createChatLog('party_chat', 0, 8).reason, 'invalid_chat_create_args');
    assert.equal(api.createChatLog('party_chat', 4097, 8).reason, 'invalid_chat_create_args');
    assert.equal(api.createChatLog('party_chat', 16, 0).reason, 'invalid_chat_create_args');
    assert.equal(api.createChatLog('party_chat', 16, 65).reason, 'invalid_chat_create_args');
    const chatCreated = api.createChatLog('party_chat', 4, 3);
    assert.equal(chatCreated.ok, true);
    assert.equal(chatCreated.chatId, 'party_chat');
    assert.equal(api.createChatLog('party_chat', 4, 3).ok, false, 'duplicate chatId must fail');

    assert.equal(api.pushChatMessage('../evil', 1, 'Alice', 'hi').reason, 'invalid_chat_push_args');
    assert.equal(api.pushChatMessage('party_chat', 0, 'Alice', 'hi').reason, 'invalid_chat_push_args');
    assert.equal(api.pushChatMessage('party_chat', 1, 'Bad\nSender', 'hi').reason, 'invalid_chat_push_args');
    assert.equal(api.pushChatMessage('party_chat', 1, 'a'.repeat(64), 'hi').reason, 'invalid_chat_push_args');
    assert.equal(api.pushChatMessage('party_chat', 1, 'Alice', '').reason, 'invalid_chat_push_args');
    assert.equal(api.pushChatMessage('party_chat', 1, 'Alice', 'bad\0msg').reason, 'invalid_chat_push_args');
    assert.equal(api.pushChatMessage('missing_chat', 1, 'Alice', 'hi').ok, false);

    for (let i = 1; i <= 6; ++i) {
      const pushed = api.pushChatMessage('party_chat', 1, 'P' + i, `[b]Msg ${i}[/b] <img src=x>`);
      assert.equal(pushed.ok, true);
    }
    const stats = api.chatStats('party_chat');
    assert.equal(stats.found, true);
    assert.equal(stats.chatId, 'party_chat');
    assert.equal(stats.totalMessages, 4, 'ring buffer must cap stored messages at maxMessages');
    assert.equal(stats.visibleCount, 3, 'visibleCount must be bounded by poolCapacity');
    assert.equal(stats.unreadCount, 0);
    assert.equal(stats.pinnedToBottom, true);
    assert.equal(stats.totalPushed, 6);
    assert.equal(stats.evictedCount, 2);

    // Unpinned unread tracking
    mock.stats.chatLogs.get('party_chat').pinnedToBottom = false;
    assert.equal(api.pushChatMessage('party_chat', 2, 'Sys', '[color=#ffaa00]Alert[/color]').ok, true);
    const unreadStats = api.chatStats('party_chat');
    assert.equal(unreadStats.pinnedToBottom, false);
    assert.equal(unreadStats.unreadCount, 1);
    assert.equal(unreadStats.totalMessages, 4);
    assert.equal(unreadStats.visibleCount, 3);

    const missingStats = api.chatStats('nonexistent_chat');
    assert.equal(missingStats.found, false);
    assert.equal(missingStats.totalMessages, 0);
    assert.equal(missingStats.visibleCount, 0);
    assert.equal(missingStats.unreadCount, 0);
    assert.equal(missingStats.pinnedToBottom, false);
    assert.equal(api.chatStats('../invalid').reason, 'invalid_chat_id');

    // Older-mock graceful fallback when Wave 7 WASM exports are absent
    {
      const savedRt = mock.mod._nova_r2d_ui_rich_text_set;
      const savedCreate = mock.mod._nova_r2d_chat_create;
      const savedPush = mock.mod._nova_r2d_chat_push;
      const savedStats = mock.mod._nova_r2d_chat_stats_json;
      delete mock.mod._nova_r2d_ui_rich_text_set;
      delete mock.mod._nova_r2d_chat_create;
      delete mock.mod._nova_r2d_chat_push;
      delete mock.mod._nova_r2d_chat_stats_json;
      try {
        assert.equal(api.setRichText('hud', 'rich_msg', '[b]Fallback[/b]').reason, 'ui_rich_text_unavailable');
        assert.equal(api.createChatLog('legacy_chat', 16, 8).reason, 'chat_log_unavailable');
        assert.equal(api.pushChatMessage('legacy_chat', 1, 'Sys', 'hi').reason, 'chat_log_unavailable');
        const fallbackStats = api.chatStats('legacy_chat');
        assert.equal(fallbackStats.found, false);
        assert.equal(fallbackStats.reason, 'chat_log_unavailable');
        assert.equal(fallbackStats.totalMessages, 0);
        assert.equal(fallbackStats.visibleCount, 0);
        assert.equal(fallbackStats.unreadCount, 0);
        assert.equal(fallbackStats.pinnedToBottom, false);
      } finally {
        mock.mod._nova_r2d_ui_rich_text_set = savedRt;
        mock.mod._nova_r2d_chat_create = savedCreate;
        mock.mod._nova_r2d_chat_push = savedPush;
        mock.mod._nova_r2d_chat_stats_json = savedStats;
      }
    }

    // Wave 12: BatchBreakStats JSON telemetry & World QuantizedYSort fail-closed checks
    {
      const bs = api.batchStats();
      assert.equal(bs.available, true);
      assert.equal(bs.totalBatches, 12);
      assert.equal(bs.mergedDrawCalls, 48);
      assert.equal(bs.breaksByTexture, 4);
      assert.equal(bs.breaksByPipeline, 2);
      assert.equal(bs.breaksByBlend, 1);
      assert.equal(bs.breaksByScissorClip, 3);
      assert.equal(bs.breaksByMaterialParams, 1);
      assert.equal(bs.breaksByCapacity, 0);
      assert.equal(bs.breaksByOther, 1);
      assert.equal(bs.totalBreaks, 12);

      const ysOk = api.setWorldYSort(-512, 2048, false);
      assert.equal(ysOk.ok, true);
      assert.equal(ysOk.lastError, '');
      assert.equal(mock.stats.worldYSortState.enabled, true);
      assert.equal(mock.stats.worldYSortState.minY, -512);
      assert.equal(mock.stats.worldYSortState.maxY, 2048);
      assert.equal(mock.stats.worldYSortState.invertY, false);

      const ysInv = api.setWorldYSort(-100, 500, true);
      assert.equal(ysInv.ok, true);
      assert.equal(mock.stats.worldYSortState.invertY, true);

      for (const bad of [
        [NaN, 100, false],
        [0, NaN, false],
        [-Infinity, 100, false],
        [0, Infinity, false],
        [200, 100, false],
        [100, 100, false],
        [0, 1e300, false],
        ['0', 100, false],
        [null, 100, false],
      ]) {
        const res = api.setWorldYSort(bad[0], bad[1], bad[2]);
        assert.equal(res.ok, false, `setWorldYSort(${bad.join(',')}) must fail closed`);
        assert.equal(res.reason, 'invalid_world_ysort_range');
      }
      assert.equal(mock.stats.worldYSortState.minY, -100, 'rejected setWorldYSort must not mutate state');
      assert.equal(mock.stats.worldYSortState.maxY, 500);
      assert.equal(mock.stats.worldYSortState.invertY, true);

      const ysClear = api.clearWorldYSort();
      assert.equal(ysClear.ok, true);
      assert.equal(mock.stats.worldYSortState.enabled, false);

      // Older-mock graceful fallback when Wave 12 WASM exports are absent
      const savedBatch = mock.mod._nova_r2d_batch_stats_json;
      const savedSetYs = mock.mod._nova_r2d_set_world_ysort;
      const savedClrYs = mock.mod._nova_r2d_clear_world_ysort;
      delete mock.mod._nova_r2d_batch_stats_json;
      delete mock.mod._nova_r2d_set_world_ysort;
      delete mock.mod._nova_r2d_clear_world_ysort;
      try {
        const fallbackBs = api.batchStats();
        assert.equal(fallbackBs.available, false);
        assert.equal(fallbackBs.reason, 'batch_stats_unavailable');
        assert.equal(fallbackBs.totalBatches, 0);
        assert.equal(fallbackBs.mergedDrawCalls, 0);
        assert.equal(api.setWorldYSort(0, 100, false).reason, 'world_ysort_unavailable');
        assert.equal(api.clearWorldYSort().reason, 'world_ysort_unavailable');
      } finally {
        mock.mod._nova_r2d_batch_stats_json = savedBatch;
        mock.mod._nova_r2d_set_world_ysort = savedSetYs;
        mock.mod._nova_r2d_clear_world_ysort = savedClrYs;
      }
    }

    // Wave 12: Web Gamepad dual-rumble haptics clamping, fail-closed rejection, and auto-mute
    const origNavDesc = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
    const makePad = (index, { withReset = true, effects = ['dual-rumble'], connected = true } = {}) => {
      const effectsLog = [];
      let resetCalls = 0;
      const vibrationActuator = {
        type: 'dual-rumble',
        effects,
        playEffect(type, params) {
          effectsLog.push({ type, ...params });
          return Promise.resolve('complete');
        },
      };
      if (withReset) {
        vibrationActuator.reset = () => {
          ++resetCalls;
          return Promise.resolve('complete');
        };
      }
      return {
        index,
        connected,
        vibrationActuator,
        effectsLog,
        get resetCalls() { return resetCalls; },
      };
    };
    const pad0 = makePad(0, { withReset: true });
    const pad1 = makePad(1, { withReset: false });
    const padUnsupported = makePad(2, { withReset: false, effects: ['trigger-rumble'] });
    const padDisconnected = makePad(3, { withReset: true, connected: false });
    let activeMockPads = [pad0, pad1, padUnsupported, padDisconnected];
    Object.defineProperty(globalThis, 'navigator', {
      configurable: true,
      writable: true,
      value: { getGamepads: () => activeMockPads },
    });
    try {
      // Clamping [0, 1] intensities and [0, 5000]ms duration
      const clamped = api.pulseHaptics(0, 1.75, 2.5, 9999);
      assert.equal(clamped.ok, true);
      assert.equal(clamped.effect, 'dual-rumble');
      assert.equal(clamped.low, 1);
      assert.equal(clamped.high, 1);
      assert.equal(clamped.durationMs, 5000);
      assert.deepEqual(pad0.effectsLog.at(-1), {
        type: 'dual-rumble',
        startDelay: 0,
        duration: 5000,
        strongMagnitude: 1,
        weakMagnitude: 1,
      });

      const mid = api.pulseHaptics(1, 0.25, 0.6, 180);
      assert.equal(mid.ok, true);
      assert.deepEqual(pad1.effectsLog.at(-1), {
        type: 'dual-rumble',
        startDelay: 0,
        duration: 180,
        strongMagnitude: 0.25,
        weakMagnitude: 0.6,
      });

      const zeroPulse = api.pulseHaptics(0, 0, 0, 0);
      assert.equal(zeroPulse.ok, true);
      assert.equal(zeroPulse.durationMs, 0);

      // Fail-closed rejection for NaN, Infinity, negative, non-integer padIndex, disconnected, unsupported
      const pad0BeforeBad = pad0.effectsLog.length;
      for (const badArgs of [
        [-1, 0.5, 0.5, 100],
        [0.5, 0.5, 0.5, 100],
        [NaN, 0.5, 0.5, 100],
        [Infinity, 0.5, 0.5, 100],
        ['0', 0.5, 0.5, 100],
        [0, NaN, 0.5, 100],
        [0, Infinity, 0.5, 100],
        [0, -Infinity, 0.5, 100],
        [0, -0.01, 0.5, 100],
        [0, 0.5, NaN, 100],
        [0, 0.5, Infinity, 100],
        [0, 0.5, -0.5, 100],
        [0, 0.5, 0.5, NaN],
        [0, 0.5, 0.5, Infinity],
        [0, 0.5, 0.5, -1],
      ]) {
        const badRes = api.pulseHaptics(...badArgs);
        assert.equal(badRes.ok, false, `pulseHaptics(${badArgs.join(',')}) must reject fail-closed`);
        assert.equal(badRes.reason, 'invalid_haptics_args');
      }
      assert.equal(pad0.effectsLog.length, pad0BeforeBad, 'rejected haptics must never invoke playEffect');
      assert.equal(api.pulseHaptics(2, 0.5, 0.5, 100).reason, 'haptics_unsupported');
      assert.equal(api.pulseHaptics(3, 0.5, 0.5, 100).reason, 'gamepad_not_connected');
      assert.equal(api.pulseHaptics(7, 0.5, 0.5, 100).reason, 'gamepad_not_connected');

      // Standalone exported helpers + missing navigator fallback
      assert.equal(host.pulseGamepadHaptics(0, 0.5, 0.5, 100, { navigatorImpl: null }).reason, 'gamepad_api_unavailable');
      const standaloneMute = host.muteAllGamepadHaptics({ navigatorImpl: { getGamepads: () => [pad0] }, reason: 'test' });
      assert.equal(standaloneMute.ok, true);
      assert.equal(standaloneMute.mutedCount, 1);

      // Auto-mute on blur (both reset() and playEffect(0,0,0) fallback) + blocked while blurred
      assert.equal(api.pulseHaptics(0, 0.8, 0.4, 400).ok, true);
      assert.equal(api.pulseHaptics(1, 0.8, 0.4, 400).ok, true);
      const pad0ResetsBeforeBlur = pad0.resetCalls;
      dom.emitWin('blur', {});
      assert.equal(pad0.resetCalls, pad0ResetsBeforeBlur + 1, 'blur must auto-mute pad0 via reset()');
      assert.deepEqual(pad1.effectsLog.at(-1), {
        type: 'dual-rumble',
        startDelay: 0,
        duration: 0,
        strongMagnitude: 0,
        weakMagnitude: 0,
      }, 'blur must auto-mute pad1 via zero-intensity fallback when reset() is absent');
      assert.equal(api.pulseHaptics(0, 0.5, 0.5, 100).reason, 'haptics_muted_background');
      dom.emitWin('focus', {});

      // Auto-mute on visibilitychange (hidden)
      assert.equal(api.pulseHaptics(0, 0.6, 0.3, 300).ok, true);
      const pad0ResetsBeforeHidden = pad0.resetCalls;
      dom.doc.hidden = true;
      dom.emitDoc('visibilitychange', {});
      assert.equal(pad0.resetCalls, pad0ResetsBeforeHidden + 1, 'visibilitychange(hidden) must auto-mute');
      assert.equal(api.pulseHaptics(0, 0.5, 0.5, 100).reason, 'haptics_muted_background');
      dom.doc.hidden = false;
      dom.emitDoc('visibilitychange', {});

      // Auto-mute on pagehide
      assert.equal(api.pulseHaptics(0, 0.6, 0.3, 300).ok, true);
      const pad0ResetsBeforePagehide = pad0.resetCalls;
      dom.emitWin('pagehide', { persisted: true });
      assert.equal(pad0.resetCalls, pad0ResetsBeforePagehide + 1, 'pagehide must auto-mute');
      assert.equal(api.pulseHaptics(0, 0.5, 0.5, 100).reason, 'haptics_muted_background');
      dom.emitWin('pageshow', { persisted: true });

      // Auto-mute on gamepaddisconnected (targeted pad & fallback all)
      assert.equal(api.pulseHaptics(0, 0.7, 0.5, 500).ok, true);
      assert.equal(api.pulseHaptics(1, 0.7, 0.5, 500).ok, true);
      const pad0ResetsBeforeDisc = pad0.resetCalls;
      const pad1LogsBeforeDisc = pad1.effectsLog.length;
      dom.emitWin('gamepaddisconnected', { gamepad: pad0 });
      assert.equal(pad0.resetCalls, pad0ResetsBeforeDisc + 1, 'gamepaddisconnected must mute disconnected pad');
      assert.equal(pad1.effectsLog.length, pad1LogsBeforeDisc, 'targeted disconnect must not mute unrelated pad');
      dom.emitWin('gamepaddisconnected', {});
      assert.deepEqual(pad1.effectsLog.at(-1), {
        type: 'dual-rumble',
        startDelay: 0,
        duration: 0,
        strongMagnitude: 0,
        weakMagnitude: 0,
      }, 'generic gamepaddisconnected must mute remaining active pads');
    } finally {
      if (origNavDesc) Object.defineProperty(globalThis, 'navigator', origNavDesc);
      else delete globalThis.navigator;
    }

    // Zero-STL & Wave 7/12 template integrity guard on runtime2d_main.cpp.tmpl
    {
      const cppPath = path.resolve(__dirname, '../../templates/web/runtime2d_main.cpp.tmpl');
      if (fs.existsSync(cppPath)) {
        const cpp = fs.readFileSync(cppPath, 'utf8');
        for (const sym of [
          'workerThreads',
          'nova_r2d_text_selection_json',
          'nova_r2d_switch_ui_theme',
          'nova_r2d_active_ui_theme',
          'nova_r2d_ui_rich_text_set',
          'nova_r2d_chat_create',
          'nova_r2d_chat_push',
          'nova_r2d_chat_stats_json',
          'nova_r2d_batch_stats_json',
          'nova_r2d_set_world_ysort',
          'nova_r2d_clear_world_ysort',
          'QueryRuntimeLastBatchBreakStats',
          'SetRuntimeWorldYSortRange',
          'ClearRuntimeWorldYSortRange',
          'SetRuntimeUiRichText',
          'CreateRuntimeUiChatLog',
          'PushRuntimeUiChatMessage',
          'QueryRuntimeUiChatLogStats',
          'QueryRuntimeUiChatLogRange',
        ]) {
          assert.ok(cpp.includes(sym), `runtime2d_main.cpp.tmpl missing ${sym}`);
        }
        assert.doesNotMatch(cpp,
          /#include\s*<(vector|string|unordered_map|map|set|algorithm|memory|functional|optional|iostream|sstream|list|deque|cmath)>/,
          'runtime2d_main.cpp.tmpl must remain strictly zero-STL (ADR-0012)');
        assert.doesNotMatch(cpp, /#include\s*["<](?:.*\/)?ui_dom\.hpp[">]/,
          'runtime2d_main.cpp.tmpl must not include private nova_ui headers');
      }
    }

    // Physical Shift keys must reach the WASM action router independently of the modifier bits.
    for (const [code, key, value, mask] of [
      ['ShiftLeft', 'Shift', 160, 1], ['ShiftRight', 'Shift', 161, 1],
      ['Minus', '-', 189, 0], ['Equal', '=', 187, 0],
    ]) {
      dom.emitWin('keydown', { code, key, shiftKey: Boolean(mask), preventDefault() {} });
      assert.deepEqual(mock.stats.keyEvents.at(-1), { code: value, down: true, repeat: false, mods: mask });
      dom.emitWin('keyup', { code, key, preventDefault() {} });
      assert.deepEqual(mock.stats.keyEvents.at(-1), { code: value, down: false, repeat: false, mods: 0 });
    }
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
    const chord = [];
    mock.mod._nova_r2d_feed_pointer_button = (key, down, x, y, id) => {
      chord.push([key, down, id]);
      return 1;
    };
    function mouse(type, button, buttons, pointerId = 15) {
      dom.emitCanvas(type, { pointerId, pointerType: 'mouse', clientX: 138, clientY: 152, button, buttons });
    }
    mouse('pointermove', -1, 3); // No capture started on this canvas.
    mouse('pointerdown', undefined, undefined);
    mouse('pointerdown', 0, 1);
    mouse('pointermove', 2, 3, 16);
    mouse('pointermove', -1, undefined);
    mouse('pointermove', 2, 3);
    mouse('pointermove', -1, 3);
    mouse('pointermove', 0, 2);
    mouse('pointerup', 2, 0);
    assert.deepEqual(chord, [[256, 1, 15], [257, 1, 15], [256, 0, 15], [257, 0, 15]]);
    for (const end of ['pointercancel', 'lostpointercapture', 'blur', 'pointerup']) {
      chord.length = 0;
      const before = mock.stats.cancelEvents.length;
      mouse('pointerdown', 2, 2);
      mouse('pointermove', -1, 3); // First move after a lost chord transition.
      if (end === 'blur') {
        dom.emitWin('blur', {});
        dom.emitWin('focus', {});
      } else mouse(end, 0, 0);
      mouse('pointerup', 0, 0);
      assert.deepEqual(chord, [[257, 1, 15], [256, 1, 15]], end);
      assert.equal(mock.stats.cancelEvents.length, before + 1, end);
      assert.equal(mock.stats.cancelEvents.at(-1).pid, 15);
    }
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

    // Dimension setters erase the frame. Checking only the final size misses
    // a tentative write followed by a rollback to the original dimensions.
    const originalSurface = mock.mod._nova_r2d_update_surface;
    {
      const c = dom.canvasEl;
      const writes = [];
      const held = { pointerId: 28, pointerType: 'touch', button: 0, clientX: 45, clientY: 80 };
      for (const k of ['width', 'height']) {
        let value = c[k];
        Object.defineProperty(c, k, { configurable: true, get: () => value,
          set(v) { writes.push([k, v]); value = v; } });
      }
      const cancels = mock.stats.cancelEvents.length;
      const touches = mock.stats.touchEvents.length;
      const timeline = [];
      let accept = false;
      mock.mod._nova_r2d_update_surface = (...args) => {
        timeline.push([c.width, c.height, mock.stats.cancelEvents.length - cancels]);
        return accept ? originalSurface(...args) : 0;
      };
      dom.emitCanvas('pointerdown', held);
      assert.throws(() => api.updateSurface(704, 400, 1), /update_surface_failed/);
      assert.deepEqual(writes, [], 'rejected manual surface preserves the drawing buffer');
      assert.equal(mock.stats.cancelEvents.length, cancels);
      assert.equal(api.snapshot().awaitingFirstFrame, false);
      dom.emitCanvas('pointerup', held);
      assert.equal(mock.stats.touchEvents.length, touches + 2, 'manual rejection preserves active capture');
      dom.emitCanvas('pointerdown', held);
      c.clientHeight = 400;
      dom.emitWin('resize', {});
      assert.deepEqual(writes, [], 'rejected responsive surface preserves the drawing buffer');
      assert.equal(mock.stats.cancelEvents.length, cancels);
      assert.equal(api.snapshot().awaitingFirstFrame, true);
      dom.emitCanvas('pointerup', held);
      assert.equal(mock.stats.cancelEvents.length, cancels + 1, 'blocked release retires old capture');
      assert.equal(mock.stats.touchEvents.length, touches + 3);
      c.clientHeight = 384;
      dom.emitWin('resize', {});
      dom.flushRaf(51);
      assert.equal(api.snapshot().awaitingFirstFrame, false);
      assert.deepEqual(writes, []);
      dom.emitCanvas('pointerdown', held);
      accept = true;
      api.updateSurface(704, 400, 1);
      assert.deepEqual(timeline, [[700, 384, 0], [700, 384, 0], [700, 384, 1]]);
      assert.deepEqual(writes, [['width', 704], ['height', 400]]);
      assert.equal(mock.stats.cancelEvents.length, cancels + 2);
      dom.emitCanvas('pointerup', held);
      dom.flushRaf(52);
      assert.equal(mock.stats.touchEvents.length, touches + 4, 'old release ignored');
      dom.emitCanvas('pointerdown', held);
      c.clientHeight = 385;
      dom.emitWin('resize', {});
      assert.deepEqual(timeline.at(-1), [704, 400, 2]);
      assert.equal(mock.stats.cancelEvents.length, cancels + 3);
      assert.deepEqual(writes.slice(-2), [['width', 700], ['height', 385]]);
      dom.emitCanvas('pointerup', held);
      c.clientHeight = 384;
      dom.emitWin('resize', {});
      dom.flushRaf(53);
      assert.equal(mock.stats.touchEvents.length, touches + 5);
      for (const k of ['width', 'height']) {
        Object.defineProperty(c, k, { configurable: true, writable: true, value: c[k] });
      }
      mock.mod._nova_r2d_update_surface = originalSurface;
    }

    // A failed resize must leave the old canvas intact, block input and retry the identical observation.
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

    // CSS safe insets must hit the same backing pixels as the touch boundary.
    const oldRect = dom.canvasEl.getBoundingClientRect;
    const oldStyle = globalThis.getComputedStyle;
    const oldDpr = globalThis.devicePixelRatio;
    let surface;
    try {
      const insets = { top: 30, bottom: 12.25, left: 15, right: 8.5 };
      globalThis.getComputedStyle = () => ({
        getPropertyValue: prop => insets[prop.slice('--nova-safe-area-'.length)] + 'px',
      });
      mock.mod._nova_r2d_update_surface = (...args) => { surface = args; return originalSurface(...args); };
      dom.canvasEl.getBoundingClientRect = () => ({
        left: 4, top: 8, width: dom.canvasEl.clientWidth, height: dom.canvasEl.clientHeight,
      });
      for (const [cw, ch, dpr] of [[390, 844, 2], [5000, 1000, 2], [391, 845, 1.25], [390, 5000, 2]]) {
        globalThis.devicePixelRatio = dpr;
        dom.canvasEl.clientWidth = cw;
        dom.canvasEl.clientHeight = ch;
        dom.emitWin('resize', {});
        dom.flushRaf(80);
        const w = Math.min(8192, Math.round(cw * dpr)), h = Math.min(8192, Math.round(ch * dpr));
        assert.deepEqual(surface, [w, h, dpr, 30 * (h / ch), 12.25 * (h / ch), 15 * (w / cw), 8.5 * (w / cw)]);
        const pointer = { pointerId: 25, pointerType: 'touch', clientX: 19, clientY: 38, button: 0 };
        dom.emitCanvas('pointerdown', pointer);
        const boundary = mock.stats.touchEvents.at(-1);
        assert.deepEqual([boundary.x, boundary.y], [surface[5], surface[3]]);
        dom.emitCanvas('pointerup', pointer);
      }
      api.updateSurface(780, 1000, 2, insets);
      assert.deepEqual(surface, [780, 1000, 2, 30, 12.25, 15, 8.5]);
      api.resize(780, 1000, 2);
      assert.deepEqual(surface, [780, 1000, 2, 30 * 0.2, 12.25 * 0.2, 30, 17]);
      // A borderless canvas can already sit inside its parent's safe padding.
      // Keep explicit backing pixels stable across duplicate resize notifications.
      const previousRoot = document.documentElement;
      try {
        document.documentElement = {clientWidth: 400, clientHeight: 800};
        globalThis.devicePixelRatio = 2;
        Object.assign(insets, {top: 60, bottom: 30, left: 20, right: 40});
        const box = {left: 20, top: 60, width: 340, height: 710};
        dom.canvasEl.getBoundingClientRect = () => box;
        dom.canvasEl.clientWidth = 340;
        dom.canvasEl.clientHeight = 710;
        dom.emitWin('resize', {});
        assert.deepEqual(surface, [680, 1420, 2, 0, 0, 0, 0]);
        box.left = 10;
        box.top = 40;
        dom.emitWin('resize', {});
        assert.deepEqual(surface, [680, 1420, 2, 40, 0, 20, 0]);
        Object.assign(box, {left: 10, top: 40, width: 360, height: 740});
        api.resize(540, 925, 1.25);
        assert.deepEqual(surface, [540, 925, 1.25, 25, 12.5, 15, 15]);
        dom.emitWin('resize', {});
        assert.deepEqual(surface, [540, 925, 1.25, 25, 12.5, 15, 15]);
        api.updateSurface(540, 925, 1.25, insets);
        assert.deepEqual(surface, [540, 925, 1.25, 60, 30, 20, 40]);
        // A fractional layout with a positive CSS transform must not overwrite an
        // explicit surface or cancel pointers on duplicate observer notifications.
        Object.assign(box, {left: 5, top: 30, width: 385.375, height: 760.25});
        dom.canvasEl.clientWidth = 308;
        dom.canvasEl.clientHeight = 1014;
        const style = globalThis.getComputedStyle;
        const layout = {width: '308.3px', height: '1013.6667px'};
        globalThis.getComputedStyle = el => el === dom.canvasEl ? layout : style(el);
        api.updateSurface(1000, 1300, 1.25, insets);
        const explicit = surface;
        onResize([{contentRect: {width: 308.3, height: 1013.6667}}]);
        dom.emitWin('resize', {});
        assert.equal(surface, explicit);
        assert.deepEqual(surface, [1000, 1300, 1.25, 60, 30, 20, 40]);
        layout.width = '309.3px';
        dom.canvasEl.clientWidth = 309;
        box.width += 1.25;
        onResize([{contentRect: {width: 309.3, height: 1013.6667}}]);
        assert.deepEqual(surface.slice(0, 3), [619, 2027, 2]);
        const changed = surface;
        dom.emitWin('resize', {});
        assert.equal(surface, changed);
        box.left = 19.75;
        box.width = 0.5;
        api.resize(800, 1600, 2);
        assert.equal(surface[5], 400);
        dom.flushRaf(88);
        const middle = {pointerId: 25, pointerType: 'touch', clientX: 20, clientY: 60, button: 0};
        dom.emitCanvas('pointerdown', middle);
        assert.equal(mock.stats.touchEvents.at(-1).x, 400);
        dom.emitCanvas('pointerup', middle);
        globalThis.getComputedStyle = style;
      } finally {
        if (previousRoot === undefined) delete document.documentElement;
        else document.documentElement = previousRoot;
      }
    } finally {
      dom.canvasEl.getBoundingClientRect = oldRect;
      dom.canvasEl.clientWidth = 700;
      dom.canvasEl.clientHeight = 420;
      globalThis.getComputedStyle = oldStyle;
      globalThis.devicePixelRatio = oldDpr;
      mock.mod._nova_r2d_update_surface = originalSurface;
      dom.emitWin('resize', {});
      dom.flushRaf(96);
    }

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

    // Script requests have no JS loadLevelAsync promise. The PAL ticket alone
    // owns the entire index chain and the final verified document.
    if (scriptLevel) {
      const rel = scriptLevel.path;
      const owner = testManifest.subpackages[scriptLevel.subpackage];
      const expectedPaths = [...owner.dependencies.filter(n => n !== 'bootstrap')
        .map(n => testManifest.subpackages[n].root), owner.root, rel];
      const dispatched = mock.stats.asyncCommits.length;
      const run = async (id, substitute, failure) => {
        levelFetches.length = 0;
        levelFault = substitute;
        const completion = mock.stats.waitForCompletion(id);
        assert.equal(mock.mod.novaOnAsyncReadSubmit(0, 1, 0, 3, 0, id, 0, 1,
          'res://' + rel, 0, levelFiles.get(rel).length), true);
        await completion;
        const prefix = substitute ? expectedPaths.slice(0, expectedPaths.indexOf(substitute.path) + 1) : expectedPaths;
        assert.deepEqual(levelFetches, prefix);
        if (failure) {
          assert.equal(mock.stats.asyncCommits.length, dispatched);
          assert.equal(mock.stats.asyncFails.at(-1).err, failure);
          assert.equal(mock.stats.asyncFails.at(-1).ticket[5], id);
        } else {
          assert.equal(mock.stats.asyncCommits.length, dispatched + 1);
          assert.deepEqual(mock.stats.asyncCommits.at(-1).bytes, levelFiles.get(rel));
          assert.equal(mock.stats.asyncCommits.at(-1).ticket[5], id);
        }
      };
      let id = 64;
      for (const path of expectedPaths) {
        await run(++id, { path, missing: true }, host.ASYNC_VFS_ERR.IO_ERROR);
        await run(++id, { path, corrupt: true }, host.ASYNC_VFS_ERR.INCOMPATIBLE_CONTENT);
        await run(++id, { path, overflow: true }, host.ASYNC_VFS_ERR.OUT_OF_CAPACITY);
      }
      // Make the clock deterministic. The fake fetch intentionally ignores
      // abort, so its late success must never reach linear memory.
      const originalTimer = globalThis.setTimeout, originalClear = globalThis.clearTimeout;
      const deadlines = new Map();
      globalThis.setTimeout = (fn, ms, ...args) => {
        if (ms !== 15000) return originalTimer(fn, ms, ...args);
        const token = {};
        deadlines.set(token, fn);
        return token;
      };
      globalThis.clearTimeout = token => {
        if (!deadlines.delete(token)) originalClear(token);
      };
      const hang = async (path, world, explicit = false) => {
        const fault = levelFault = { path };
        const started = new Promise(resolve => { fault.started = resolve; });
        fault.hang = new Promise(resolve => { fault.release = resolve; });
        const ticket = [0, 1, 0, world, 0, ++id, 0, 1];
        const submit = () => mock.mod.novaOnAsyncReadSubmit(...ticket, 'res://' + rel, 0, levelFiles.get(rel).length);
        if (explicit) {
          mock.mod._nova_r2d_submit_level_read = submit;
          fault.response = api.loadLevelAsync({ path: 'res://' + rel });
        } else assert.equal(submit(), true);
        fault.signal = await started;
        fault.ticket = ticket;
        return fault;
      };
      try {
        const late = [];
        const beforeTimeout = mock.stats.asyncFails.length;
        for (const path of expectedPaths) {
          const fault = await hang(path, 3);
          assert.equal(deadlines.size, 1, 'single script read deadline');
          const completion = mock.stats.waitForCompletion(id);
          deadlines.values().next().value();
          await completion;
          assert.equal(fault.signal.aborted, true);
          assert.equal(deadlines.size, 0);
          assert.equal(mock.stats.asyncFails.at(-1).err, host.ASYNC_VFS_ERR.IO_ERROR);
          assert.deepEqual(mock.stats.asyncFails.at(-1).ticket, fault.ticket);
          late.push(fault);
        }
        const canceled = await hang(rel, 3);
        mock.mod.novaOnAsyncReadCancel(...canceled.ticket);
        assert.equal(canceled.signal.aborted, true);
        const previous = await hang(owner.root, 3);
        api.restart();
        assert.equal(previous.signal.aborted, true);
        const manual = await hang(rel, 4, true);
        assert.equal(deadlines.size, 0, 'explicit loadLevelAsync has its own contract');
        mock.mod.novaOnAsyncReadCancel(...manual.ticket);
        assert.equal((await manual.response).staleDropped, true);
        const newest = await hang(rel, 4);
        const fetchCount = levelFetches.length;
        const retired = [canceled, previous, manual];
        // These producers ignore AbortSignal. Reporting cancellation before
        // their transport settles would release the PAL reservation too early.
        await new Promise(resolve => setImmediate(resolve));
        assert.equal(mock.stats.asyncFails.length, beforeTimeout + expectedPaths.length);
        for (const fault of retired) {
          mock.mod.novaOnAsyncReadCancel(...fault.ticket);
          assert.equal(mock.mod.novaOnAsyncReadSubmit(...fault.ticket, 'res://' + rel, 0, levelFiles.get(rel).length),
            false, 'a canceled ticket remains reserved until the producer exits');
        }
        for (const fault of [...late, ...retired]) fault.release();
        await new Promise(resolve => setImmediate(resolve));
        assert.equal(levelFetches.length, fetchCount, 'late index must not submit the body');
        assert.equal(mock.stats.asyncCommits.length, dispatched);
        assert.equal(mock.stats.asyncFails.length, beforeTimeout + expectedPaths.length + retired.length);
        for (const fault of retired) {
          const matches = mock.stats.asyncFails.filter(x => x.ticket?.[5] === fault.ticket[5]);
          assert.equal(matches.length, 1);
          assert.deepEqual(matches[0].ticket, fault.ticket);
          assert.equal(matches[0].err, host.ASYNC_VFS_ERR.CANCELED);
        }
        assert.equal(deadlines.size, 1);
        assert.equal(newest.signal.aborted, false);
        newest.release();
        await mock.stats.waitForCompletion(id);
        assert.equal(deadlines.size, 0);
        assert.deepEqual(mock.stats.asyncCommits.at(-1).ticket, newest.ticket);
        assert.deepEqual(mock.stats.asyncCommits.at(-1).bytes, levelFiles.get(rel));
      } finally {
        globalThis.setTimeout = originalTimer;
        globalThis.clearTimeout = originalClear;
        delete mock.mod._nova_r2d_submit_level_read;
      }
    }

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

    // A lost context can be reported after a failed advance. Resume only
    // the faulted loop, and only after redrawing the committed frame.
    const advance = mock.mod._nova_r2d_advance_frame;
    const afterRecovery = [];
    const logError = console.error;
    const errors = [];
    const cancels = mock.stats.cancelEvents.length;
    dom.emitCanvas('pointerdown', { pointerType: 'touch', pointerId: 37, button: 0,
      clientX: 60, clientY: 50, preventDefault() {} });
    const originalLastError = mock.mod._nova_r2d_last_error;
    const frameFailure = 'frame (code=4, stage=7, position=13)';
    const errorPtr = mock.mod._malloc(128);
    mock.mod.stringToUTF8(frameFailure, errorPtr, 128);
    mock.mod._nova_r2d_last_error = () => errorPtr;
    mock.mod._nova_r2d_advance_frame = () => 0;
    console.error = (...args) => errors.push(args);
    try {
      dom.flushRaf(880);
      assert.equal(mock.stats.cancelEvents.length, cancels + 1);
      assert.equal(mock.stats.cancelEvents.at(-1).pid, 37);
      assert.equal(dom.statusEl.dataset.reason, 'frame_failed');
      assert.equal(api.contextRecoveryState().lastRecoveryError, 'advance_failed:' + frameFailure);
      mock.mod._nova_r2d_last_error = originalLastError;
      mock.mod._free(errorPtr);
      dom.statusEl.button.onclick();
      assert.equal(api.contextRecoveryState().loopFaulted, false);
      mock.mod._nova_r2d_advance_frame = () => { dom.setGlLost(true); return 0; };
      dom.flushRaf(900);
    } finally { console.error = logError; }
    assert.equal(errors.length, 2);
    assert.equal(api.contextRecoveryState().loopFaulted, true);
    mock.mod._nova_r2d_advance_frame = dt => { afterRecovery.push(dt); return 1; };
    mock.mod._nova_r2d_context_restored = originalRestore;
    const codes = [2, 1];
    mock.mod._nova_r2d_render = () => codes.shift() ?? 1;
    lose();
    restore();
    dom.flushRaf(920);
    assert.deepEqual(afterRecovery, []);
    assert.equal(api.contextRecoveryState().loopFaulted, false);
    dom.flushRaf(936);
    dom.flushRaf(952);
    assert.deepEqual(afterRecovery, [0, 0.016]);
    api.stopLoop();
    lose();
    restore();
    dom.flushRaf(968);
    assert.deepEqual(afterRecovery, [0, 0.016], 'explicit stop survives device recovery');
    mock.mod._nova_r2d_advance_frame = advance;
    api.startLoop();

    // A busy result may follow committed simulation work. Redraw its latest state
    // on subsequent rAFs without closing the input gate or replaying the advance.
    {
      const advance = mock.mod._nova_r2d_advance_frame;
      const beforeBusy = api.snapshot().gpuBackpressureFrames;
      const calls = [], draws = [2, 3, 1];
      const held = mock.stats.keyEvents.length;
      const glErrors = dom.getGlErrorCalls();
      mock.mod._nova_r2d_advance_frame = dt => { calls.push(dt); return calls.length === 1 ? 2 : 1; };
      mock.mod._nova_r2d_render = () => draws.shift() ?? 1;
      mock.stats.resetSnapshotCalls();
      dom.resetStatusWrites();
      dom.flushRaf(980);
      dom.emitWin('keydown', { code: 'KeyA', key: 'a', preventDefault() {} });
      dom.flushRaf(996);
      dom.emitWin('keyup', { code: 'KeyA', key: 'a', preventDefault() {} });
      dom.flushRaf(1012);
      dom.flushRaf(1028);
      assert.deepEqual(calls, [0], 'busy advance may already have committed the tick');
      assert.equal(draws.length, 0);
      assert.deepEqual(mock.stats.keyEvents.slice(held).map(e => e.down), [true, false]);
      assert.equal(mock.stats.snapshotCalls, 0);
      assert.equal(dom.getStatusWrites(), 0);
      assert.equal(dom.getGlErrorCalls(), glErrors);
      assert.equal(api.snapshot().gpuBackpressureFrames, beforeBusy + 2);
      assert.equal(api.snapshot().awaitingFirstFrame, false);
      dom.flushRaf(1044);
      assert.deepEqual(calls, [0, 0.064], 'only the kernel limits elapsed wall time');
      mock.mod._nova_r2d_render = originalRender;
      mock.mod._nova_r2d_advance_frame = advance;
    }

    // Running and manually driven presentation share the last committed world.
    {
      let submitted = 0;
      const deltas = [];
      mock.mod._nova_r2d_advance_frame = dt => { deltas.push(dt); return 2; };
      mock.mod._nova_r2d_render = () => { ++submitted; return 1; };
      dom.flushRaf(1060);
      api.setPaused(true);
      dom.flushRaf(1076);
      assert.deepEqual([submitted, deltas.length], [1, 1], 'pause permits redraw only');
      api.setPaused(false);
      dom.flushRaf(1092);
      assert.equal(api.render().frameResultCode, 1);
      dom.flushRaf(1108);
      assert.deepEqual([submitted, deltas.length], [2, 3], 'explicit draw consumed the retry');
      api.updateSurface(640, 384, 1);
      dom.flushRaf(1124);
      dom.flushRaf(1140);
      assert.deepEqual([submitted, deltas.length], [3, 4], 'surface redraw consumed the retry');
      assert.equal(deltas.at(-1), 0);
      lose();
      restore();
      dom.flushRaf(1156);
      assert.deepEqual([submitted, deltas.length], [4, 5], 'new device supersedes busy frame');
      assert.equal(deltas.at(-1), 0);
      api.stopLoop();
      mock.mod._nova_r2d_advance_frame = dt => { deltas.push(dt); return 1; };
      assert.equal(api.advanceFrame(0.125).frameResultCode, 1);
      assert.equal(deltas.at(-1), 0.125);
      api.startLoop();
      dom.flushRaf(1172);
      assert.deepEqual([submitted, deltas.length], [4, 7], 'explicit advance supersedes busy frame');
      mock.mod._nova_r2d_advance_frame = () => 2;
      dom.flushRaf(1188);
      mock.mod._nova_r2d_render = () => 0;
      console.error = (...args) => errors.push(args);
      try { dom.flushRaf(1204); } finally { console.error = logError; }
      assert.equal(api.contextRecoveryState().loopFaulted, true);
      assert.match(api.contextRecoveryState().lastRecoveryError, /^render_failed:/);
      mock.mod._nova_r2d_render = originalRender;
      mock.mod._nova_r2d_advance_frame = advance;
      dom.statusEl.button.onclick();
      assert.equal(api.contextRecoveryState().loopFaulted, false);
    }

    // A deadline alone would fault a throttled tab. Frames alone would
    // reject short GPU stalls. Count only a contiguous foreground wait.
    {
      const draws = [];
      let result = 2;
      mock.mod._nova_r2d_advance_frame = () => 2;
      mock.mod._nova_r2d_render = () => { draws.push(result); return result; };
      const start = api.snapshot().gpuBackpressureFrames;
      mock.stats.resetSnapshotCalls();
      dom.resetStatusWrites();
      const glBeforeWait = dom.getGlErrorCalls();
      for (let t = 1300; t < 1500; t += 10) dom.flushRaf(t);
      assert.equal(draws.length, 19);
      assert.equal(mock.stats.snapshotCalls, 0);
      assert.equal(dom.getStatusWrites(), 0);
      assert.equal(dom.getGlErrorCalls(), glBeforeWait);
      dom.emitWin('blur', {});
      dom.flushRaf(6500);
      dom.emitWin('focus', {});
      dom.flushRaf(6600);
      dom.flushRaf(12000);
      assert.equal(api.contextRecoveryState().loopFaulted, false, 'few throttled callbacks');
      result = 1;
      dom.flushRaf(12010);
      assert.equal(api.snapshot().gpuBackpressureFrames, start + 22);
      dom.flushRaf(12020);
      result = 2;
      for (let i = 1; i <= 6; ++i) dom.flushRaf(12020 + i * 10);
      api.resize(640, 384);
      dom.flushRaf(18000);
      assert.equal(api.contextRecoveryState().loopFaulted, false, 'new surface');
      for (let i = 1; i <= 6; ++i) dom.flushRaf(18000 + i * 10);
      lose();
      restore();
      dom.flushRaf(24100);
      assert.equal(api.contextRecoveryState().firstFrameRedrawFailed, false, 'new device');
      result = 1;
      dom.flushRaf(24110);
      dom.flushRaf(24200);
      result = 2;
      for (let i = 1; i <= 6; ++i) dom.flushRaf(24200 + i * 500);
      assert.equal(api.contextRecoveryState().loopFaulted, false);
      console.error = (...args) => errors.push(args);
      try { dom.flushRaf(29200); } finally { console.error = logError; }
      assert.equal(api.contextRecoveryState().lastRecoveryError, 'frame_backpressure_timeout');
      assert.equal(dom.statusEl.dataset.reason, 'frame_failed');
      const cutoff = draws.length;
      dom.flushRaf(35000);
      assert.equal(draws.length, cutoff, 'fault stops automatic redrawing');
      result = 1;
      dom.statusEl.button.onclick();
      assert.equal(api.contextRecoveryState().loopFaulted, false);
      dom.flushRaf(36000);
      const beforeNoOutput = api.snapshot().gpuBackpressureFrames;
      result = 3;
      console.error = (...args) => errors.push(args);
      try {
        for (let i = 1; i <= 7; ++i) dom.flushRaf(36000 + i * 1000);
      } finally { console.error = logError; }
      assert.equal(api.snapshot().gpuBackpressureFrames, beforeNoOutput);
      assert.equal(api.contextRecoveryState().lastRecoveryError, 'frame_no_output_timeout');
      mock.mod._nova_r2d_render = originalRender;
      mock.mod._nova_r2d_advance_frame = advance;
      dom.statusEl.button.onclick();
      assert.equal(api.contextRecoveryState().loopFaulted, false);
    }

    // A continuously rejected automatic layout cannot leave the old frame
    // silently swallowing input for an unbounded number of visible callbacks.
    {
      const surface = mock.mod._nova_r2d_update_surface;
      const width = dom.canvasEl.width;
      const height = dom.canvasEl.height;
      const before = mock.stats.advanceCalls;
      const original = dom.canvasEl.clientHeight;
      let calls = 0;
      mock.mod._nova_r2d_update_surface = () => { ++calls; return 0; };
      dom.canvasEl.clientHeight = original + 11;
      dom.emitWin('resize', {});
      dom.flushRaf(50000);
      dom.flushRaf(58000);
      assert.equal(api.contextRecoveryState().lastRecoveryError, '', 'throttled callbacks alone are insufficient');
      dom.emitWin('blur', {});
      dom.flushRaf(60000);
      dom.emitWin('focus', {});
      for (let i=0; i<10; ++i) dom.flushRaf(65000+i*10);
      assert.equal(api.contextRecoveryState().lastRecoveryError, '', 'background must reset the wait');
      dom.flushRaf(70000);
      assert.equal(api.contextRecoveryState().lastRecoveryError, 'surface_update_timeout');
      assert.equal(api.contextRecoveryState().retryAvailable, true);
      assert.equal(api.feedKey(65, true), false);
      assert.equal(dom.canvasEl.width, width);
      assert.equal(dom.canvasEl.height, height);
      assert.equal(mock.stats.advanceCalls, before);
      const atTimeout = calls;
      for (let i=1; i<30; ++i) dom.flushRaf(70000+i*10);
      assert.equal(calls, atTimeout, 'pending failure must not re-enter WASM every frame');
      api.retryContextRecovery();
      assert.equal(calls, atTimeout+1, 'one explicit retry');
      assert.equal(api.contextRecoveryState().retryAvailable, true, 'still actionable after a rejected retry');
      assert.equal(api.snapshot().awaitingFirstFrame, true, 'failure cannot unlock input');
      mock.mod._nova_r2d_update_surface = surface;
      dom.canvasEl.clientHeight = original;
      dom.emitWin('resize', {});
      dom.flushRaf(70500);
      assert.equal(api.snapshot().awaitingFirstFrame, false, 'withdrawn invalid layout resumes without a click');
      assert.equal(api.contextRecoveryState().lastRecoveryError, '');
      assert.equal(api.contextRecoveryState().retryAvailable, false);
      assert.equal(mock.stats.advanceCalls, before, 'only a confirmed redraw may open input');
      // The physical surface can become valid again without another observer notification.
      const stall = (start, size) => {
        mock.mod._nova_r2d_update_surface = () => { ++calls; return 0; };
        dom.canvasEl.clientHeight = size;
        dom.emitWin('resize', {});
        for (let i=0;i<7;++i) dom.flushRaf(start+i*50);
        assert.equal(api.contextRecoveryState().retryAvailable, false);
        dom.flushRaf(start+5000);
        assert.equal(api.contextRecoveryState().retryAvailable, true);
        assert.equal(api.contextRecoveryState().lastRecoveryError, 'surface_update_timeout');
        assert.equal(api.contextRecoveryState().consecutiveRecoveryFailures, 0);
        mock.mod._nova_r2d_update_surface = surface;
      };
      stall(80000, original+18);
      dom.flushRaf(85999);
      assert.equal(api.snapshot().awaitingFirstFrame, true);
      dom.flushRaf(86000);
      assert.equal(api.snapshot().awaitingFirstFrame, false);
      assert.equal(api.contextRecoveryState().retryAvailable, false);
      assert.equal(mock.stats.advanceCalls, before);
      stall(90000, original+19);
      api.updateSurface(777, 393, 1.2);
      dom.flushRaf(95010);
      assert.equal(dom.canvasEl.width, 777);
      assert.equal(api.contextRecoveryState().retryAvailable, false);
      assert.equal(api.snapshot().awaitingFirstFrame, false);
      assert.equal(mock.stats.advanceCalls, before);
      stall(100000, original+20);
      assert.equal(api.retryContextRecovery().ok, true);
      assert.equal(api.contextRecoveryState().retryAvailable, false);
      assert.equal(api.snapshot().awaitingFirstFrame, false);
      assert.equal(mock.stats.advanceCalls, before);
      dom.canvasEl.clientHeight = original;
      dom.emitWin('resize', {});
      dom.flushRaf(106000);
    }

    // TD-018 + Wave 12: shutdown cancels pending controls, auto-mutes haptics on dispose, and rejects host retryContextRecovery.
    let disposeMuteResets = 0;
    const disposePad = {
      index: 0,
      connected: true,
      vibrationActuator: {
        type: 'dual-rumble',
        playEffect: () => Promise.resolve('complete'),
        reset: () => { ++disposeMuteResets; return Promise.resolve('complete'); },
      },
    };
    const disposeNavDesc = Object.getOwnPropertyDescriptor(globalThis, 'navigator');
    Object.defineProperty(globalThis, 'navigator', {
      configurable: true,
      writable: true,
      value: { getGamepads: () => [disposePad] },
    });
    try {
      assert.equal(api.pulseHaptics(0, 0.5, 0.5, 250).ok, true);
      mock.mod._nova_r2d_context_restored = () => { ++attempts; return 0; };
      lose();
      const resetsAfterLose = disposeMuteResets;
      assert.ok(resetsAfterLose >= 1, 'webglcontextlost must auto-mute haptics');
      restore();
      const afterExit = button().onclick;
      api.shutdown();
      delete globalThis.__novaRuntime2D;
      assert.equal(disposeMuteResets, resetsAfterLose + 1, 'host dispose/shutdown must auto-mute haptics');
      assert.equal(api.pulseHaptics(0, 0.5, 0.5, 100).reason, 'haptics_disposed');
      assert.equal(dom.statusEl.button, null);
      assert.equal(dom.statusEl.reloadButton, null);
      afterExit();
      assert.equal(api.retryContextRecovery().reason, 'shutdown');
      assert.equal(attempts, 8, 'shutdown cancels pending controls');
    } finally {
      if (disposeNavDesc) Object.defineProperty(globalThis, 'navigator', disposeNavDesc);
      else delete globalThis.navigator;
    }

  } finally {
    globalThis.__novaRuntime2D?.shutdown();
    if (prev.ResizeObserver === undefined) delete globalThis.ResizeObserver;
    else globalThis.ResizeObserver = prev.ResizeObserver;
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
  if (standaloneMode) {
    require('./ime.cjs')(host);
    await checkHostPurificationAndAsyncVfs();
    console.log('Standalone Web host, IME/selection, AsyncVFS, and theme checks passed');
    return;
  }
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
  require('./ime.cjs')(host);
  await checkHostPurificationAndAsyncVfs();
  console.log(config.profile, 'Web package integrity, host purification, and AsyncVFS checks passed');
}

check().catch(error => { console.error(error); process.exitCode = 1; });
