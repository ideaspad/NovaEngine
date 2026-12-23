'use strict';
// TD-025 + TD-018 + TD-017 Web Host Cold-Start Wiring & Recovery 5-Dimension Node Verification
// Usage: node test_web_cold_start.cjs <populated_pkg_dir> <empty_pkg_dir> <mode_label>
const assert = require('node:assert/strict');
const crypto = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { performance } = require('node:perf_hooks');

const [populatedDir, emptyDir, modeLabel] = process.argv.slice(2);
assert.ok(populatedDir && emptyDir && modeLabel, 'expected <populatedDir> <emptyDir> <modeLabel>');

function sha256Hex(buf) {
  return crypto.createHash('sha256').update(buf).digest('hex');
}

function loadHostExecutable(pkgDir, tag) {
  const hostPath = path.join(pkgDir, 'nova_web_host.js');
  const raw = fs.readFileSync(hostPath, 'utf8');
  const markerBytes = Buffer.from('td025-node-exec-' + tag, 'utf8');
  const markerSha = sha256Hex(markerBytes);
  const patched = raw.replace(
    'const NOVA_WEB_EXECUTABLE = null;',
    `const NOVA_WEB_EXECUTABLE = Object.freeze({integrity:'sha256-td025',glueSha256:'${markerSha}',sha256:'${markerSha}'});`
  );
  const cjsPath = path.join(pkgDir, `_td025_exec_${tag}.cjs`);
  fs.writeFileSync(cjsPath, patched, 'utf8');
  delete require.cache[require.resolve(cjsPath)];
  return { host: require(cjsPath), markerBytes, markerSha };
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
    for (const fn of (map.get(type) || []).slice()) fn(ev);
  }
  let glLost = false;
  const fakeGl = {
    isContextLost: () => glLost,
    getError: () => 0,
    getExtension: () => null,
  };
  const statusEl = {
    dataset: {},
    hidden: false,
    _text: '',
    button: null,
    reloadButton: null,
    get textContent() { return this._text; },
    set textContent(v) { this._text = v; this.button = null; this.reloadButton = null; },
    prepend(btn) {
      assert.equal(this.button, null);
      this.button = btn;
      btn.remove = () => { if (this.button === btn) this.button = null; };
    },
    append(btn) {
      assert.equal(this.reloadButton, null);
      this.reloadButton = btn;
      btn.remove = () => { if (this.reloadButton === btn) this.reloadButton = null; };
    },
  };
  const canvasEl = {
    width: 640, height: 384, clientWidth: 640, clientHeight: 384,
    getBoundingClientRect: () => ({ left: 0, top: 0, width: 640, height: 384 }),
    getContext: type => type === 'webgl2' ? fakeGl : null,
    addEventListener: (t, fn, o) => add(canvasListeners, t, fn, o),
    setPointerCapture: () => {},
    releasePointerCapture: () => {},
    hasPointerCapture: () => false,
    focus() { doc.activeElement = this; },
  };
  const doc = {
    hidden: false,
    activeElement: null,
    documentElement: {},
    head: { appendChild() {} },
    createElement(tag) {
      assert.equal(tag, 'button');
      const attrs = {};
      return {
        style: {},
        attrs,
        setAttribute(k, v) { attrs[k] = String(v); },
        getAttribute(k) { return attrs[k]; },
        focus() { doc.activeElement = this; },
      };
    },
    getElementById: id => id === 'nova-canvas' ? canvasEl : (id === 'nova-status' ? statusEl : null),
    addEventListener: (t, fn, o) => add(docListeners, t, fn, o),
  };
  const win = { addEventListener: (t, fn, o) => add(winListeners, t, fn, o) };
  const rafQueue = [];
  let nextRaf = 1;
  return {
    win, doc, canvasEl, statusEl, fakeGl,
    setGlLost: v => { glLost = v; },
    emitWin: (t, e) => emit(winListeners, t, e),
    emitCanvas: (t, e) => emit(canvasListeners, t, e),
    requestAnimationFrame: fn => { const id = nextRaf++; rafQueue.push({ id, fn }); return id; },
    cancelAnimationFrame: id => {
      const idx = rafQueue.findIndex(x => x.id === id);
      if (idx >= 0) rafQueue.splice(idx, 1);
    },
    flushRaf: nowMs => {
      for (const item of rafQueue.splice(0, rafQueue.length)) item.fn(nowMs);
    },
  };
}

const startupBindings = [
  'novaMountInitialPackage', 'novaProjectLocales', 'novaLocaleFallbacks',
  'novaProjectTextures', 'novaProjectUiFiles',
];

function assertStartupReleased(rec, expectedMountResults) {
  assert.equal(rec.stats.initCalled, 1);
  assert.deepEqual(rec.stats.mountResults, expectedMountResults);
  for (const key of startupBindings) {
    assert.equal(Object.hasOwn(rec.mod, key), false, 'startup binding retained: ' + key);
  }
  assert.equal(rec.stats.liveAllocs.size, 0, 'startup temporary buffers must be released');
}

function makeRecordingWasmModule(expectedManifest, {
  failMount = false, failMaterial = false, skipMount = false, duplicateMount = false,
} = {}) {
  let heapU8 = new Uint8Array(4 * 1024 * 1024);
  let bump = 1024;
  const liveAllocs = new Set();
  let lastError = '';
  let devGen = 1;
  let surfVer = 1;
  let simTick = 5;
  let contextLost = false;
  let contextLostCount = 0;
  let contextRestoredCount = 0;
  let initCalled = 0;
  let abiChecked = false;
  let shutdownCalled = 0;
  let hostShutdownCalled = 0;
  let mounting = false;
  const mountResults = [];
  function shutdownInternal() {
    assert.equal(mounting, false, 'cleanup must run after the startup callback unwinds');
    ++shutdownCalled;
  }
  const clicks = [];
  const configured = [];
  const mounted = [];
  const materials = [];
  let restoreImpl = () => { contextLost = false; ++contextRestoredCount; ++devGen; lastError = ''; return 1; };
  let renderImpl = () => 1;

  const allocStr = s => {
    const b = Buffer.from(String(s || ''), 'utf8');
    const p = bump;
    bump = (bump + b.length + 1 + 7) & ~7;
    heapU8.set(b, p);
    heapU8[p + b.length] = 0;
    return p;
  };
  const readStr = (ptr, maxLen) => {
    if (!ptr) return '';
    let end = ptr;
    const limit = typeof maxLen === 'number' ? Math.min(heapU8.length, ptr + maxLen) : heapU8.length;
    while (end < limit && heapU8[end] !== 0) ++end;
    return Buffer.from(heapU8.subarray(ptr, end)).toString('utf8');
  };

  const mod = {
    get HEAPU8() { return heapU8; },
    lengthBytesUTF8: s => Buffer.byteLength(String(s || ''), 'utf8'),
    stringToUTF8: (s, ptr, max) => {
      const b = Buffer.from(String(s || ''), 'utf8');
      const n = Math.min(b.length, Math.max(0, max - 1));
      heapU8.set(b.subarray(0, n), ptr);
      heapU8[ptr + n] = 0;
    },
    UTF8ToString: readStr,
    _malloc: n => {
      const p = bump;
      bump = (bump + Math.max(1, n) + 7) & ~7;
      liveAllocs.add(p);
      return p;
    },
    _free: p => {
      assert.ok(liveAllocs.delete(p), 'double or invalid free ptr=' + p);
    },
    _nova_r2d_verify_runtime_abi: (game, build, schema) => {
      assert.equal(initCalled, 0);
      assert.equal(abiChecked, false);
      assert.deepEqual([readStr(game), readStr(build), readStr(schema)],
        [expectedManifest.gameId, expectedManifest.buildId, expectedManifest.apiSchemaSha256]);
      abiChecked = true;
      return 1;
    },
    _nova_r2d_init: (...args) => {
      assert.ok(abiChecked, 'runtime identity must be verified before initialization');
      assert.equal(args.length, 27);
      ++initCalled;
      const mount = mod.novaMountInitialPackage;
      assert.equal(typeof mount, 'function');
      for (const key of startupBindings.slice(1)) assert.ok(Array.isArray(mod[key]), key);
      if (skipMount) return 1; // Simulate obsolete glue which never calls the hook.
      // Mirror NovaJsMountInitialPackage and nova_r2d_init in runtime2d_main.cpp.
      mounting = true;
      try {
        mountResults.push(mount());
        if (duplicateMount) mountResults.push(mount());
      } finally {
        mounting = false;
      }
      if (mountResults.at(-1) !== 1) {
        shutdownInternal();
        return 0;
      }
      return 1;
    },
    _nova_r2d_configure_presentation: (spine, compute, reqMode, empty) => {
      assert.ok(mounting, 'profile configured outside startup callback');
      configured.push({ spine: Boolean(spine), compute: Boolean(compute), reqMode, empty: Boolean(empty) });
      return 1;
    },
    _nova_r2d_mount_presentation_catalog: (catPtr, catLen, payPtr, payLen, empty, spine, apiPtr, shaderPtr) => {
      assert.ok(mounting, 'catalog mounted outside startup callback');
      if (failMount) {
        lastError = 'injected_catalog_mount_failure';
        return 0;
      }
      const catBytes = catLen > 0 ? Buffer.from(heapU8.subarray(catPtr, catPtr + catLen)) : Buffer.alloc(0);
      const payBytes = payLen > 0 ? Buffer.from(heapU8.subarray(payPtr, payPtr + payLen)) : Buffer.alloc(0);
      mounted.push({
        catSha: sha256Hex(catBytes),
        catLen,
        paySha: sha256Hex(payBytes),
        payLen,
        empty: Boolean(empty),
        spine: Boolean(spine),
        apiSha: readStr(apiPtr),
        shaderSha: readStr(shaderPtr),
      });
      return 1;
    },
    _nova_r2d_register_project_material: (slotId, blend, isMesh, matPtr, passPtr, vsPtr, fsPtr, mPtr, vtxPtr, checkVtx) => {
      assert.ok(mounting, 'material registered outside startup callback');
      if (failMaterial) {
        lastError = 'injected_material_register_failure';
        return 0;
      }
      materials.push({
        slotId,
        blend,
        isMesh: Boolean(isMesh),
        materialId: readStr(matPtr),
        passId: readStr(passPtr),
        vsSha: readStr(vsPtr),
        fsSha: readStr(fsPtr),
        matSha: readStr(mPtr),
        vtxSha: readStr(vtxPtr),
        checkVtx: Boolean(checkVtx),
      });
      return 1;
    },
    _nova_r2d_shutdown: () => {
      ++hostShutdownCalled;
      shutdownInternal();
      return allocStr(JSON.stringify({ deviceClean: true, liveResources: 0, pendingDeferred: 0 }));
    },
    _nova_r2d_last_error: () => allocStr(lastError),
    _nova_r2d_device_generation: () => devGen,
    _nova_r2d_surface_version: () => surfVer,
    _nova_r2d_width: () => 640,
    _nova_r2d_height: () => 384,
    _nova_r2d_render: () => renderImpl(),
    _nova_r2d_advance_frame: () => { ++simTick; return 1; },
    _nova_r2d_step_fixed: (n) => { simTick += Math.max(1, n | 0); return 1; },
    _nova_r2d_set_paused: () => {},
    _nova_r2d_set_suspend_reason: () => 1,
    _nova_r2d_update_surface: () => { ++surfVer; return 1; },
    _nova_r2d_context_lost: () => { contextLost = true; ++contextLostCount; lastError = 'DeviceLost'; return 1; },
    _nova_r2d_context_restored: () => restoreImpl(),
    _nova_r2d_feed_key_mod: () => 1,
    _nova_r2d_feed_pointer_move: () => 1,
    _nova_r2d_feed_pointer_button: (code, down) => { clicks.push(down); return 1; },
    _nova_r2d_feed_pointer_cancel: () => 1,
    _nova_r2d_click_pointer: () => 1,
    _nova_r2d_snapshot_json: () => allocStr(JSON.stringify({
      initialized: true,
      simTick,
      kernelTick: simTick,
      deviceLost: contextLost,
      surfaceVersion: surfVer,
      webgl2: {
        isWebGL2: !contextLost,
        contextLost,
        contextLostCount,
        contextRestoredCount,
        deviceGeneration: devGen,
        rejectedLostSubmits: 0,
        glError: 0,
      },
      presentation: {
        initialized: mounted.length > 0 || configured.length > 0,
        catalogMounted: mounted.length > 0,
        explicitEmptyCatalog: mounted.length > 0 ? mounted.at(-1).empty : false,
        catalogMountEpoch: mounted.length,
        catalogRecordCount: mounted.length > 0 && !mounted.at(-1).empty ? 1 : 0,
        materialActiveCount: contextLost ? 0 : materials.length,
        materialStaleCount: contextLost ? materials.length : 0,
        spineEnabled: configured.length > 0 ? configured.at(-1).spine : false,
        computeEnabled: false,
      },
    })),
  };

  return {
    mod,
    setRestoreImpl: fn => { restoreImpl = fn; },
    setRenderImpl: fn => { renderImpl = fn; },
    setLastError: s => { lastError = s; },
    stats: {
      liveAllocs, configured, mounted, materials, clicks, mountResults,
      get hostShutdownCalled() { return hostShutdownCalled; },
      get initCalled() { return initCalled; },
      get shutdownCalled() { return shutdownCalled; },
      get simTick() { return simTick; },
      get devGen() { return devGen; },
    },
  };
}

function makePkgFetcher(pkgDir, manifestObj, markerBytes, markerPaths, { missingRel = null, corruptRel = null, corruptManifestText = null } = {}) {
  return async url => {
    const rel = url.pathname.slice(1);
    if (rel === missingRel) return new Response(null, { status: 404 });
    if (rel === 'build-manifest.json') {
      if (corruptManifestText !== null) return new Response(corruptManifestText);
      return new Response(JSON.stringify(manifestObj));
    }
    if (markerPaths.includes(rel)) return new Response(markerBytes);
    const full = path.join(pkgDir, rel);
    if (!fs.existsSync(full)) return new Response(null, { status: 404 });
    const buf = Buffer.from(fs.readFileSync(full));
    if (rel === corruptRel && buf.length > 0) buf[0] ^= 0xFF;
    return new Response(buf);
  };
}

function attachSyntheticExecArtifacts(manifest, wasmModule, markerBytes, markerSha) {
  const m = structuredClone(manifest);
  for (const p of [wasmModule, 'nova_web_runtime2d.js']) {
    if (!m.artifacts.some(a => a.path === p)) {
      m.artifacts.push({ path: p, bundleId: 'shell', sizeBytes: markerBytes.length, sha256: markerSha });
    }
  }
  return m;
}

(async () => {
  const pop = loadHostExecutable(populatedDir, 'pop');
  const emp = loadHostExecutable(emptyDir, 'emp');
  const popManifestBase = attachSyntheticExecArtifacts(
    JSON.parse(fs.readFileSync(path.join(populatedDir, 'build-manifest.json'), 'utf8')),
    pop.host.NOVA_WEB_HOST_CONFIG.wasmModule, pop.markerBytes, pop.markerSha
  );
  const empManifestBase = attachSyntheticExecArtifacts(
    JSON.parse(fs.readFileSync(path.join(emptyDir, 'build-manifest.json'), 'utf8')),
    emp.host.NOVA_WEB_HOST_CONFIG.wasmModule, emp.markerBytes, emp.markerSha
  );

  const prev = {
    document: globalThis.document,
    window: globalThis.window,
    location: globalThis.location,
    fetch: globalThis.fetch,
    requestAnimationFrame: globalThis.requestAnimationFrame,
    cancelAnimationFrame: globalThis.cancelAnimationFrame,
    createNovaRuntime2D: globalThis.createNovaRuntime2D,
  };

  const bootLatenciesMs = [];
  const recoveryLatenciesMs = [];

  try {
    // ------------------------------------------------------------------------
    // 1. NORMAL: Populated NPAC catalog + 2 custom materials + profile switches cold start
    // ------------------------------------------------------------------------
    const dom1 = makeFakeDomAndGl();
    const rec1 = makeRecordingWasmModule(popManifestBase);
    let reloadCount = 0;
    globalThis.document = dom1.doc;
    globalThis.window = dom1.win;
    globalThis.location = { reload() { ++reloadCount; } };
    globalThis.requestAnimationFrame = dom1.requestAnimationFrame;
    globalThis.cancelAnimationFrame = dom1.cancelAnimationFrame;
    globalThis.createNovaRuntime2D = async () => { dom1.canvasEl.getContext('webgl2'); return rec1.mod; };
    globalThis.fetch = makePkgFetcher(
      populatedDir, popManifestBase, pop.markerBytes,
      [pop.host.NOVA_WEB_HOST_CONFIG.wasmModule, 'nova_web_runtime2d.js']
    );

    const tBoot0 = performance.now();
    const boot1 = await pop.host.bootWebHost('https://td025.invalid/');
    const tBoot1 = performance.now();
    bootLatenciesMs.push(tBoot1 - tBoot0);
    assert.equal(boot1.ok, true, JSON.stringify(boot1));
    assertStartupReleased(rec1, [1]);
    assert.equal(rec1.stats.shutdownCalled, 0);
    assert.equal(rec1.stats.liveAllocs.size, 0, 'zero WASM temp heap leaks after cold start');
    assert.equal(rec1.stats.configured.length, 1);
    assert.equal(rec1.stats.configured[0].compute, false);
    assert.equal(rec1.stats.mounted.length, 1);
    assert.equal(rec1.stats.mounted[0].empty, false);
    assert.equal(rec1.stats.mounted[0].catSha, popManifestBase.presentationCatalog.catalogSha256);
    assert.equal(rec1.stats.mounted[0].paySha, popManifestBase.presentationCatalog.payloadSha256);
    assert.equal(rec1.stats.materials.length, popManifestBase.projectShaderMaterials.length);
    assert.ok(rec1.stats.materials.length >= 2, 'expected >= 2 custom project materials registered');

    const api1 = globalThis.__novaRuntime2D;
    const pState = api1.presentationState();
    assert.equal(pState.catalogMounted, true);
    assert.equal(pState.explicitEmptyCatalog, false);
    assert.equal(pState.registeredMaterials, rec1.stats.materials.length);
    assert.equal(pState.computeEnabled, false);

    // ------------------------------------------------------------------------
    // 2. TD-018 FAILURE & RECOVERY: First rebuild failure -> accessible #nova-retry / #nova-reload ->
    //    committed ticks preserved -> first click after full frame works
    // ------------------------------------------------------------------------
    dom1.flushRaf(16);
    const committedTick = rec1.stats.simTick;
    let rebuildAttempts = 0;
    rec1.setRestoreImpl(() => { ++rebuildAttempts; rec1.setLastError('gpu_oom'); return 0; });
    dom1.setGlLost(true);
    dom1.emitCanvas('webglcontextlost', { preventDefault() {} });
    dom1.setGlLost(false);
    dom1.emitCanvas('webglcontextrestored');
    assert.equal(rebuildAttempts, 1);
    assert.equal(dom1.statusEl.dataset.reason, 'context_restore_failed');
    assert.equal(dom1.statusEl.button.id, 'nova-retry');
    assert.equal(dom1.statusEl.button.getAttribute('aria-label'), 'Retry graphics recovery');
    assert.equal(dom1.statusEl.reloadButton, null);
    assert.equal(rec1.stats.simTick, committedTick);

    // 2nd failure -> persistent failure + #nova-reload accessible
    dom1.statusEl.button.onclick();
    assert.equal(rebuildAttempts, 2);
    assert.equal(dom1.statusEl.dataset.recoveryPersistent, 'true');
    assert.equal(dom1.statusEl.reloadButton.id, 'nova-reload');
    assert.equal(dom1.statusEl.reloadButton.getAttribute('aria-label'), 'Reload page');
    assert.equal(rec1.stats.simTick, committedTick);

    // 3rd attempt via #nova-retry succeeds; measure real recovery latency.
    rec1.setRestoreImpl(() => { ++rebuildAttempts; rec1.setLastError(''); return 1; });
    const tRec0 = performance.now();
    dom1.statusEl.button.onclick();
    const tRec1 = performance.now();
    recoveryLatenciesMs.push(tRec1 - tRec0);
    assert.equal(rebuildAttempts, 3);
    assert.equal(api1.snapshot().awaitingFirstFrame, false);
    assert.equal(rec1.stats.simTick, committedTick, 'committed ticks preserved across recovery');
    assert.equal(dom1.doc.activeElement, dom1.canvasEl, 'canvas regains focus');
    assert.equal(dom1.statusEl.hidden, true);
    assert.equal(dom1.statusEl.button, null);
    assert.equal(dom1.statusEl.reloadButton, null);
    // First click after full frame works once!
    const ptr = { pointerId: 1, pointerType: 'mouse', button: 0, clientX: 80, clientY: 90 };
    dom1.emitCanvas('pointerdown', ptr);
    dom1.emitCanvas('pointerup', ptr);
    assert.deepEqual(rec1.stats.clicks, [1, 0]);
    api1.shutdown();
    assert.equal(rec1.stats.shutdownCalled, 1);
    assert.equal(rec1.stats.hostShutdownCalled, 1);
    assert.equal(rec1.stats.mounted.length, 1, 'graphics recovery must not remount the catalog');

    // ------------------------------------------------------------------------
    // 3. BOUNDARY: Explicit empty catalog (32B NPAC, 0B payload) + Multi-tab isolation
    // ------------------------------------------------------------------------
    const dom2 = makeFakeDomAndGl();
    const rec2 = makeRecordingWasmModule(empManifestBase);
    globalThis.document = dom2.doc;
    globalThis.window = dom2.win;
    globalThis.requestAnimationFrame = dom2.requestAnimationFrame;
    globalThis.cancelAnimationFrame = dom2.cancelAnimationFrame;
    globalThis.createNovaRuntime2D = async () => { dom2.canvasEl.getContext('webgl2'); return rec2.mod; };
    globalThis.fetch = makePkgFetcher(
      emptyDir, empManifestBase, emp.markerBytes,
      [emp.host.NOVA_WEB_HOST_CONFIG.wasmModule, 'nova_web_runtime2d.js']
    );
    const tEmp0 = performance.now();
    const boot2 = await emp.host.bootWebHost('https://td025.invalid/');
    bootLatenciesMs.push(performance.now() - tEmp0);
    assert.equal(boot2.ok, true, JSON.stringify(boot2));
    assertStartupReleased(rec2, [1]);
    assert.equal(rec2.stats.shutdownCalled, 0);
    assert.equal(rec2.stats.mounted.length, 1);
    assert.equal(rec2.stats.mounted[0].empty, true);
    assert.equal(rec2.stats.mounted[0].catLen, 32);
    assert.equal(rec2.stats.mounted[0].payLen, 0);
    assert.equal(rec2.stats.materials.length, 0);
    assert.equal(rec2.stats.liveAllocs.size, 0);
    globalThis.__novaRuntime2D.shutdown();
    assert.equal(rec2.stats.shutdownCalled, 1);
    assert.equal(rec2.stats.hostShutdownCalled, 1);

    // Multi-tab isolation: 2 live tabs sharing storage must not collide or attribute live sibling as crash.
    const sharedMemLeases = new Map();
    const sharedMemStore = { markers: new Map(), dedup: new Set() };
    const regTabA = pop.host.createActiveSessionRegistry({
      gameId: pop.host.NOVA_WEB_HOST_CONFIG.gameId, storageImpl: null, broadcastChannelImpl: null, sharedMemoryLeases: sharedMemLeases,
    });
    const regTabB = pop.host.createActiveSessionRegistry({
      gameId: pop.host.NOVA_WEB_HOST_CONFIG.gameId, storageImpl: null, broadcastChannelImpl: null, sharedMemoryLeases: sharedMemLeases,
    });
    const sidA = pop.host.splitSessionId64(pop.host.generateSessionId64(regTabA.listActiveSessions())).decimal;
    regTabA.acquireLease(sidA);
    const storeA = pop.host.createSessionCrashStore({
      gameId: pop.host.NOVA_WEB_HOST_CONFIG.gameId,
      buildId: pop.host.NOVA_WEB_HOST_CONFIG.buildId,
      artifactDigest: pop.markerSha,
      indexedDBImpl: null, sharedMemoryStore: sharedMemStore, activeSessionRegistry: regTabA,
    });
    const repA = await storeA.reconcileAndBeginSession(sidA);
    assert.equal(repA.attributed.length, 0);

    const sidB = pop.host.splitSessionId64(pop.host.generateSessionId64(regTabB.listActiveSessions())).decimal;
    assert.notEqual(sidA, sidB, 'multi-tab session IDs must be distinct');
    regTabB.acquireLease(sidB);
    const storeB = pop.host.createSessionCrashStore({
      gameId: pop.host.NOVA_WEB_HOST_CONFIG.gameId,
      buildId: pop.host.NOVA_WEB_HOST_CONFIG.buildId,
      artifactDigest: pop.markerSha,
      indexedDBImpl: null, sharedMemoryStore: sharedMemStore, activeSessionRegistry: regTabB,
    });
    const repB = await storeB.reconcileAndBeginSession(sidB);
    assert.equal(repB.attributed.length, 0, 'active sibling tab must NOT be attributed as crash');
    await storeA.endSessionCleanly(sidA);
    await storeB.endSessionCleanly(sidB);
    regTabA.releaseLease(sidA);
    regTabB.releaseLease(sidB);

    // ------------------------------------------------------------------------
    // 4. FAILURE: Corrupt manifest, missing catalog, tampered catalog, digest/profile/material mismatches, WASM rollback
    // ------------------------------------------------------------------------
    async function expectBootFail(expectedReason, mutateManifest, fetchOpts = {}, wasmOpts = {}) {
      const m = structuredClone(popManifestBase);
      if (mutateManifest) mutateManifest(m);
      const domF = makeFakeDomAndGl();
      const recF = makeRecordingWasmModule(popManifestBase, wasmOpts);
      globalThis.document = domF.doc;
      globalThis.window = domF.win;
      globalThis.requestAnimationFrame = domF.requestAnimationFrame;
      globalThis.cancelAnimationFrame = domF.cancelAnimationFrame;
      globalThis.createNovaRuntime2D = async () => { domF.canvasEl.getContext('webgl2'); return recF.mod; };
      globalThis.fetch = makePkgFetcher(
        populatedDir, m, pop.markerBytes,
        [pop.host.NOVA_WEB_HOST_CONFIG.wasmModule, 'nova_web_runtime2d.js'],
        fetchOpts
      );
      const res = await pop.host.bootWebHost('https://td025.invalid/');
      assert.equal(res.ok, false, `expected failure ${expectedReason}, got ok`);
      assert.equal(res.reason, expectedReason, `expected ${expectedReason}, got ${JSON.stringify(res)}`);
      assert.equal(recF.stats.liveAllocs.size, 0, `WASM temp leak on failure ${expectedReason}`);
      if (Object.keys(wasmOpts).length) {
        assertStartupReleased(recF, wasmOpts.skipMount ? [] : wasmOpts.duplicateMount ? [1, 0] : [0]);
        assert.equal(recF.stats.shutdownCalled, 1, `rollback must shutdown WASM on ${expectedReason}`);
        assert.equal(recF.stats.hostShutdownCalled, wasmOpts.skipMount ? 1 : 0,
          'JS must roll back successful init only, failed init already owns cleanup');
        assert.equal(recF.stats.configured.length, wasmOpts.skipMount ? 0 : 1);
        assert.equal(recF.stats.mounted.length, wasmOpts.skipMount || wasmOpts.failMount ? 0 : 1);
        assert.equal(recF.stats.materials.length, wasmOpts.duplicateMount ? m.projectShaderMaterials.length : 0);
      } else {
        assert.equal(recF.stats.initCalled, 0, 'invalid package must be rejected before init');
        assert.equal(recF.stats.shutdownCalled, 0);
      }
      return res;
    }

    await expectBootFail('invalid_manifest', null, { corruptManifestText: '{corrupt json' });
    await expectBootFail('artifact_unavailable', null, { missingRel: popManifestBase.presentationCatalog.catalogPath });
    await expectBootFail('hash_mismatch', null, { corruptRel: popManifestBase.presentationCatalog.catalogPath });
    await expectBootFail('presentation_catalog_mismatch', m => { delete m.presentationCatalog; });
    await expectBootFail('presentation_catalog_mismatch', m => { m.presentationCatalog.recordCount += 1; });
    await expectBootFail('presentation_profile_mismatch', m => { delete m.presentationProfile; });
    await expectBootFail('project_materials_mismatch', m => { m.projectShaderMaterials[0].materialId = 'mat.tampered'; });
    const missing = await expectBootFail('presentation_config_failed', null, {}, { skipMount: true });
    assert.equal(missing.detail, 'missing synchronous startup package hook');
    const duplicate = await expectBootFail('presentation_config_failed', null, {}, { duplicateMount: true });
    assert.equal(duplicate.detail, 'duplicate startup package mount');
    const mountFail = await expectBootFail('presentation_catalog_mount_failed', null, {}, { failMount: true });
    assert.match(mountFail.detail, /injected_catalog_mount_failure/);
    const materialFail = await expectBootFail('project_material_register_failed', null, {}, { failMaterial: true });
    assert.match(materialFail.detail, /injected_material_register_failure/);

    // Direct helper negative checks for Compute on WebGL2, Spine spoof, summarySha256 tamper, material layout mismatch.
    function readMatchingProfile(profile) {
      const fields = { presentationProfile: profile, presentationFeatures: popManifestBase.presentationFeatures };
      return pop.host.readPresentationProfile({ ...popManifestBase, ...fields }, fields, null);
    }
    await assert.rejects(
      () => pop.host.readPresentationProfile(popManifestBase, { presentationProfile: popManifestBase.presentationProfile }, null),
      err => err?.reason === 'presentation_features_mismatch'
    );
    const badProf = structuredClone(popManifestBase.presentationProfile);
    badProf.summarySha256 = 'a'.repeat(64);
    await assert.rejects(
      () => readMatchingProfile(badProf),
      err => err?.reason === 'presentation_profile_digest_mismatch'
    );
    const badCompCore = structuredClone(popManifestBase.presentationProfile);
    delete badCompCore.summarySha256;
    badCompCore.profileTier = 'enhanced';
    badCompCore.compute.enabled = true;
    badCompCore.summarySha256 = sha256Hex(Buffer.from(pop.host.canonicalJsonString(badCompCore), 'utf8'));
    await assert.rejects(
      () => readMatchingProfile(badCompCore),
      err => err?.reason === 'compute_unsupported_backend'
    );
    const badMat = structuredClone(popManifestBase.projectShaderMaterials);
    badMat[0].vsLayoutSha256 = 'f'.repeat(64);
    const prewarmBytes = fs.readFileSync(path.join(populatedDir, popManifestBase.prewarmManifest.path));
    assert.throws(
      () => pop.host.readProjectShaderMaterials(
        { projectShaderMaterials: badMat },
        { projectShaderMaterials: badMat },
        { json: prewarmBytes }
      ),
      err => err?.reason === 'project_material_layout_mismatch'
    );

    // #35 presentationFeatures compatibility (valid match + mismatch rejection) & shared materialSlotId dedup/collision.
    const featsOk = {
      spineEnabled: Boolean(popManifestBase.presentationProfile.spine.enabled),
      computeEnabled: Boolean(popManifestBase.presentationProfile.compute.enabled),
      spineRuntimeMode: 'disabled',
      computeRequestedMode: 'Auto',
      officialSpineVendorAdmitted: false,
    };
    const profWithFeats = await pop.host.readPresentationProfile(
      { ...popManifestBase, presentationFeatures: featsOk },
      { ...popManifestBase, presentationFeatures: featsOk },
      null
    );
    assert.equal(profWithFeats.present, true);
    assert.equal(profWithFeats.computeEnabled, false);
    await assert.rejects(
      () => pop.host.readPresentationProfile(
        { ...popManifestBase, presentationFeatures: { ...featsOk, computeEnabled: true } },
        { ...popManifestBase, presentationFeatures: { ...featsOk, computeEnabled: true } },
        null
      ),
      err => err?.reason === 'compute_unsupported_backend'
    );
    await assert.rejects(
      () => pop.host.readPresentationProfile(
        { ...popManifestBase, presentationFeatures: { ...featsOk, spineEnabled: true } },
        { ...popManifestBase, presentationFeatures: { ...featsOk, spineEnabled: true } },
        null
      ),
      err => err?.reason === 'presentation_features_mismatch'
    );

    const sharedSlotMats = structuredClone(popManifestBase.projectShaderMaterials);
    sharedSlotMats[0].materialSlotId = 17;
    sharedSlotMats[1].materialSlotId = 18;
    const dupVariant = structuredClone(sharedSlotMats[0]);
    dupVariant.orientation = 'RenderTarget';
    sharedSlotMats.push(dupVariant);
    const parsedShared = pop.host.readProjectShaderMaterials(
      { projectShaderMaterials: sharedSlotMats },
      { projectShaderMaterials: sharedSlotMats },
      { json: prewarmBytes }
    );
    assert.equal(parsedShared.length, 2, 'identical (materialId, passId) variants sharing materialSlotId deduplicate cleanly');
    const collidingSlotMats = structuredClone(popManifestBase.projectShaderMaterials);
    collidingSlotMats[0].materialSlotId = 17;
    collidingSlotMats[1].materialSlotId = 17;
    assert.throws(
      () => pop.host.readProjectShaderMaterials(
        { projectShaderMaterials: collidingSlotMats },
        { projectShaderMaterials: collidingSlotMats },
        { json: prewarmBytes }
      ),
      err => err?.reason === 'invalid_project_materials' && err?.detail === 'slot_collision_17'
    );

    const avgBootMs = bootLatenciesMs.reduce((a, b) => a + b, 0) / bootLatenciesMs.length;
    const avgRecMs = recoveryLatenciesMs.reduce((a, b) => a + b, 0) / recoveryLatenciesMs.length;
    console.log(`TD025_WEB_METRICS_${modeLabel.toUpperCase()} ` + JSON.stringify({
      mode: modeLabel,
      bootAvgMs: Number(avgBootMs.toFixed(3)),
      recoveryAvgMs: Number(avgRecMs.toFixed(3)),
      materialsRegistered: rec1.stats.materials.length,
    }));
    console.log(`PASS TD025_WEB_COLD_START_${modeLabel.toUpperCase()}`);
  } finally {
    globalThis.__novaRuntime2D?.shutdown?.();
    globalThis.document = prev.document;
    globalThis.window = prev.window;
    globalThis.location = prev.location;
    globalThis.fetch = prev.fetch;
    globalThis.requestAnimationFrame = prev.requestAnimationFrame;
    globalThis.cancelAnimationFrame = prev.cancelAnimationFrame;
    globalThis.createNovaRuntime2D = prev.createNovaRuntime2D;
    delete globalThis.__novaRuntime2D;
  }
})().catch(err => {
  console.error(err);
  process.exitCode = 1;
});
