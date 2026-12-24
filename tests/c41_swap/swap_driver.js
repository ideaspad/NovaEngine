(function (globalScope) {
  'use strict';
  // Single-page WebGL2 hot-swap driver for the sealed 800,885 B Brotli C41.wasm shell.
  // Drives: A -> bad envelope reject (A continues) -> bad magic reject (A continues)
  //         -> bad binding reject (A continues) -> altered module hash reject (A continues)
  //         -> hot-swap B (verify distinct rules, coords, events, rendered pixels)
  //         -> hot-swap back to A (verify clean restoration & stale-click isolation).

  const CANVAS_WIDTH = 720;
  const CANVAS_HEIGHT = 1280;
  const MAX_FETCH_BYTES = 16 * 1024 * 1024;
  const MAX_MANIFEST_BYTES = 256 * 1024;
  const FETCH_TIMEOUT_MS = 15000;
  const SCRIPT_LOAD_TIMEOUT_MS = 15000;
  const TOUCH_TIMEOUT_MS = 10000;
  const FRAME_TIMEOUT_MS = 10000;
  const MAX_TICK_DELTA = 1000;
  const MAX_SYNTHETIC_CLICKS = 64;
  const CONTROL_CHAR_RE = /[\x00-\x1f\x7f]/;
  const SAFE_ASSET_RE = /^[A-Za-z0-9._-]+$/;
  const REQUIRED_MOD_EXPORTS = [
    '_malloc',
    '_free',
    '_boot',
    '_ui_init',
    '_ui_open',
    '_ui_render',
    '_ui_click',
    '_ui_close',
    '_active_bytes',
    '_scene',
    '_release_graphics',
    '_nova_read',
    '_nova_event_count',
    '_nova_compiler_entry_count',
    '_nova_source_read_count',
    '_nova_restore_load',
    '_nova_reset',
    '_nova_step',
    '_nova_shutdown',
  ];

  const now = () => performance.now();
  const assert = (ok, message) => {
    if (!ok) {
      throw new Error(message);
    }
  };

  const encodeUtf8 = (s) => new TextEncoder().encode(s);
  const decodeUtf8 = (b) => new TextDecoder('utf8', { fatal: true }).decode(b);

  function isPlainObject(value) {
    return value !== null && typeof value === 'object' && !Array.isArray(value);
  }

  function assertSafeAssetUrl(url) {
    assert(typeof url === 'string' && url.length > 0 && url.length <= 128, 'invalid asset URL length');
    assert(!CONTROL_CHAR_RE.test(url), 'asset URL contains NUL or control characters');
    assert(
      SAFE_ASSET_RE.test(url) && !url.includes('..') && !url.startsWith('.'),
      'unsafe asset URL rejected: ' + url,
    );
    return url;
  }

  function assertSafeText(value, label, maxLen = 256) {
    assert(typeof value === 'string' && value.length > 0 && value.length <= maxLen, label + ': expected safe non-empty string');
    assert(!CONTROL_CHAR_RE.test(value), label + ': NUL or control character forbidden');
    return value;
  }

  function parseJsonStrict(bytes, label) {
    assert(bytes instanceof Uint8Array, label + ': expected Uint8Array');
    assert(bytes.byteLength > 0 && bytes.byteLength <= MAX_MANIFEST_BYTES, label + ': size out of bounds');
    assert(!bytes.includes(0), label + ': embedded NUL byte forbidden');
    const text = decodeUtf8(bytes);
    let parsed;
    try {
      parsed = JSON.parse(text);
    } catch (err) {
      throw new Error(label + ': invalid JSON (' + err.message + ')');
    }
    assert(isPlainObject(parsed), label + ': top-level JSON must be an object');
    return parsed;
  }

  function validateManifests(manifestA, manifestB) {
    assert(isPlainObject(manifestA), 'A.json: expected object');
    assert(isPlainObject(manifestB), 'B.json: expected object');
    const bindingA = assertSafeText(manifestA.binding, 'A.json.binding', 512);
    const bindingB = assertSafeText(manifestB.binding, 'B.json.binding', 512);
    assert(bindingA === bindingB, 'manifest binding mismatch between A.json and B.json');

    const buttonA = assertSafeText(manifestA.button, 'A.json.button', 64);
    assert(Array.isArray(manifestA.views) && manifestA.views.length >= 1, 'A.json.views: expected non-empty array');
    const hudTemplateA = assertSafeText(manifestA.views[0], 'A.json.views[0]', 128);
    assert(hudTemplateA.includes('%d'), 'A.json.views[0] missing %d placeholder');

    const buttonB = assertSafeText(manifestB.button, 'B.json.button', 64);
    const hudTemplateB = assertSafeText(manifestB.hudTemplate, 'B.json.hudTemplate', 128);
    assert(hudTemplateB.includes('%d'), 'B.json.hudTemplate missing %d placeholder');

    return {
      progA: Object.freeze({ name: 'A', button: buttonA, hudTemplate: hudTemplateA }),
      progB: Object.freeze({ name: 'B', button: buttonB, hudTemplate: hudTemplateB }),
    };
  }

  function nextFrame() {
    return new Promise((resolve, reject) => {
      let settled = false;
      let rafId = 0;
      const timer = setTimeout(() => {
        if (settled) {
          return;
        }
        settled = true;
        if (typeof cancelAnimationFrame === 'function') {
          cancelAnimationFrame(rafId);
        }
        reject(new Error('requestAnimationFrame timed out (' + FRAME_TIMEOUT_MS + 'ms)'));
      }, FRAME_TIMEOUT_MS);
      rafId = requestAnimationFrame((ts) => {
        if (settled) {
          return;
        }
        settled = true;
        clearTimeout(timer);
        resolve(ts);
      });
    });
  }

  async function fetchBytes(url) {
    assertSafeAssetUrl(url);
    const controller = typeof AbortController === 'function' ? new AbortController() : null;
    const timer = controller
      ? setTimeout(() => controller.abort(), FETCH_TIMEOUT_MS)
      : null;
    try {
      const options = controller
        ? { cache: 'no-store', signal: controller.signal }
        : { cache: 'no-store' };
      const res = await fetch(url, options);
      assert(res && res.ok, 'fetch failed: ' + url + ' (' + (res ? res.status : 'no response') + ')');
      const bytes = new Uint8Array(await res.arrayBuffer());
      assert(
        bytes.byteLength > 0 && bytes.byteLength <= MAX_FETCH_BYTES,
        'fetch size out of bounds for ' + url + ' (' + bytes.byteLength + ' bytes)',
      );
      return bytes;
    } finally {
      if (timer !== null) {
        clearTimeout(timer);
      }
    }
  }

  const trace = {
    origin: performance.timeOrigin,
    device: null,
    loads: [],
    frames: [],
    errors: [],
    memory: [],
    touches: [],
    provenance: [],
    screenshots: {},
    pageLoadCount: 0,
    instances: 0,
    leaks: -1,
    uiLiveGeometries: -1,
  };
  globalScope.__c41SwapTrace = trace;
  globalScope.trace = trace;

  let canvas = null;
  let pointerListenerAttached = false;
  let scriptLoaded = false;
  let running = false;
  let gl = null;
  let mod = null;
  let activeProgram = null;
  let generation = 0;
  let sequence = 0;
  let lastId = 0;
  let pending = 0;
  let touchResolve = null;

  function sampleMemory(stage) {
    const heap = performance.memory;
    return {
      stage,
      ms: Number(now().toFixed(3)),
      wasmBytes: mod.HEAPU8.byteLength,
      foundationBytes: mod._active_bytes(),
      jsUsedBytes: heap ? heap.usedJSHeapSize : null,
      jsTotalBytes: heap ? heap.totalJSHeapSize : null,
    };
  }

  function checkGL(stage) {
    const err = gl.getError();
    if (err) {
      trace.errors.push({ stage, err });
    }
    assert(!err && !gl.isContextLost(), stage + ' GL error ' + err);
  }

  function assertModuleExports(instance) {
    assert(isPlainObject(instance), 'C41 WASM module instantiation returned non-object');
    assert(instance.HEAPU8 instanceof Uint8Array, 'C41 WASM module missing HEAPU8');
    for (const name of REQUIRED_MOD_EXPORTS) {
      assert(typeof instance[name] === 'function', 'C41 WASM module missing export: ' + name);
    }
  }

  function withWasmBytes(bytes, fn) {
    assert(bytes instanceof Uint8Array, 'withWasmBytes expected Uint8Array');
    assert(bytes.length <= MAX_FETCH_BYTES, 'withWasmBytes payload exceeds limit: ' + bytes.length);
    const ptr = mod._malloc(bytes.length + 1) >>> 0;
    assert(ptr !== 0, 'WASM _malloc failed for ' + bytes.length + ' bytes');
    try {
      const heap = mod.HEAPU8;
      assert(
        ptr + bytes.length + 1 <= heap.byteLength,
        'WASM _malloc pointer out of bounds: ' + ptr + '+' + (bytes.length + 1) + ' > ' + heap.byteLength,
      );
      heap.set(bytes, ptr);
      heap[ptr + bytes.length] = 0;
      return fn(ptr, bytes.length);
    } finally {
      mod._free(ptr);
    }
  }

  function withWasmString(str, label, fn) {
    assertSafeText(str, label, 512);
    return withWasmBytes(encodeUtf8(str), fn);
  }

  function readState() {
    assert(activeProgram !== null, 'readState called without an active program');
    const tick = mod._nova_read(0);
    const score = mod._nova_read(1);
    const x = mod._nova_read(2);
    const y = mod._nova_read(3);
    const actions = mod._nova_read(4);
    const events = mod._nova_read(5);
    const totalEvents = mod._nova_event_count();
    for (const [k, v] of [
      ['tick', tick],
      ['score', score],
      ['x', x],
      ['y', y],
      ['actions', actions],
      ['events', events],
      ['totalEvents', totalEvents],
    ]) {
      assert(Number.isSafeInteger(v), 'non-integer HostState field ' + k + '=' + v);
    }
    const text = activeProgram.hudTemplate.replace('%d', () => String(score));
    return {
      program: activeProgram.name,
      generation,
      tick,
      score,
      x,
      y,
      actions,
      events,
      totalEvents,
      text,
    };
  }

  function readPixels(x, y, w = 1, h = 1) {
    assert(
      Number.isInteger(x) &&
      Number.isInteger(y) &&
      Number.isInteger(w) &&
      Number.isInteger(h) &&
      w > 0 &&
      h > 0 &&
      x >= 0 &&
      y >= 0 &&
      x + w <= CANVAS_WIDTH &&
      y + h <= CANVAS_HEIGHT,
      'readPixels out of canvas bounds: (' + x + ',' + y + ',' + w + ',' + h + ')',
    );
    const data = new Uint8Array(w * h * 4);
    gl.readPixels(x, CANVAS_HEIGHT - y - h, w, h, gl.RGBA, gl.UNSIGNED_BYTE, data);
    return data;
  }

  function isSpritePixel(px) {
    // graphics.cpp draws sprite with vec4(0.18, 0.86, 0.65, 1.0) -> G ~= 219, R ~= 46.
    return px[1] > 190 && px[0] < 90;
  }

  function isBgPixel(px) {
    // graphics.cpp clears to (0.04, 0.08, 0.15, 1.0) -> G ~= 20.
    return px[1] < 60;
  }

  function renderAndVerifyFrame(label, screenshotKey = null) {
    const s = readState();
    mod._scene(s.x, s.y);
    const uiDraws = withWasmString(s.text, label + '.hudText', (ptr) => mod._ui_render(ptr));
    assert(uiDraws >= 2, label + ': RmlUi draws < 2 (' + uiDraws + ')');

    // Verify Chinese HUD text rasterization inside #hud (180..540, 192..264).
    const hudRegion = readPixels(180, 192, 360, 72);
    let hudHash = 2166136261;
    let hudInk = 0;
    for (let i = 0; i < hudRegion.length; i += 4) {
      hudHash = Math.imul(hudHash ^ hudRegion[i], 16777619);
      if (hudRegion[i] > 210 && hudRegion[i + 1] > 210) {
        ++hudInk;
      }
    }
    assert(hudInk > 50, label + ': empty HUD text raster (' + hudInk + ')');

    // Verify RmlUi button background pixel (#2353c7) inside #action.
    const btnPx = readPixels(246, 314);
    assert(btnPx[2] > 145 && btnPx[0] < 80, label + ': unexpected button pixel ' + Array.from(btnPx));

    // Verify 64x64 sprite bounds at (s.x, s.y) on all four edges + outside pixels.
    assert(
      s.x >= 33 && s.x <= CANVAS_WIDTH - 32 && s.y >= 33 && s.y <= CANVAS_HEIGHT - 32,
      label + ': sprite center out of safe bounds (' + s.x + ',' + s.y + ')',
    );
    const left = readPixels(s.x - 32, s.y);
    const right = readPixels(s.x + 31, s.y);
    const outsideLeft = readPixels(s.x - 33, s.y);
    const top = readPixels(s.x, s.y - 32);
    const bottom = readPixels(s.x, s.y + 31);
    const outsideTop = readPixels(s.x, s.y - 33);
    assert(
      isSpritePixel(left) && isSpritePixel(right) && isBgPixel(outsideLeft) &&
      isSpritePixel(top) && isSpritePixel(bottom) && isBgPixel(outsideTop),
      label + ': sprite bounds mismatch at (' + s.x + ',' + s.y + ') ' +
        JSON.stringify({
          left: Array.from(left),
          right: Array.from(right),
          outsideLeft: Array.from(outsideLeft),
          top: Array.from(top),
          bottom: Array.from(bottom),
          outsideTop: Array.from(outsideTop),
        }),
    );

    checkGL(label);
    const entry = {
      label,
      ms: Number(now().toFixed(3)),
      ...s,
      uiDraws,
      hudInk,
      hudHash: hudHash >>> 0,
    };
    trace.frames.push(entry);
    if (screenshotKey !== null) {
      assert(
        typeof screenshotKey === 'string' && /^[a-z0-9_-]{1,64}$/i.test(screenshotKey),
        'invalid screenshotKey: ' + screenshotKey,
      );
      const dataUrl = canvas.toDataURL('image/png');
      assert(
        typeof dataUrl === 'string' && dataUrl.startsWith('data:image/png;base64,'),
        label + ': canvas.toDataURL did not return a PNG data URL',
      );
      trace.screenshots[screenshotKey] = dataUrl;
    }
    return entry;
  }

  function recordProvenance(stage) {
    const compilerEntryCount = mod._nova_compiler_entry_count();
    const sourceReadCount = mod._nova_source_read_count();
    assert(compilerEntryCount === 0, stage + ': compilerEntryCount != 0 (' + compilerEntryCount + ')');
    assert(sourceReadCount === 0, stage + ': sourceReadCount != 0 (' + sourceReadCount + ')');
    trace.provenance.push({ stage, compilerEntryCount, sourceReadCount });
  }

  async function restoreLoad(label, nvprogUrl, programMeta, expectedRc) {
    const beforeMem = sampleMemory('before:' + label);
    const beforeState = activeProgram ? JSON.stringify(readState()) : null;
    const blob = await fetchBytes(nvprogUrl);
    const t0 = now();
    const rc = withWasmBytes(blob, (ptr, len) => mod._nova_restore_load(ptr, len, 0));
    const loadMs = Number((now() - t0).toFixed(3));
    recordProvenance(label);
    assert(rc === expectedRc, label + ': expected rc=' + expectedRc + ', got ' + rc);

    if (rc === 0) {
      assert(mod._nova_reset() === 0, label + ': _nova_reset failed');
      activeProgram = programMeta;
      ++generation;
      pending = 0;
      assert(
        withWasmString(programMeta.button, label + '.button', (ptr) => mod._ui_open(ptr)) === 1,
        label + ': _ui_open failed',
      );
    } else if (beforeState !== null) {
      const afterState = JSON.stringify(readState());
      assert(afterState === beforeState, label + ': failed restore mutated active state: ' + afterState);
    }

    const afterMem = sampleMemory('after:' + label);
    trace.loads.push({
      label,
      url: nvprogUrl,
      blobBytes: blob.length,
      rc,
      expectedRc,
      loadMs,
      before: beforeMem,
      after: afterMem,
    });
    return rc;
  }

  function routeClick(id, x = 360, y = 350) {
    assert(Number.isSafeInteger(id) && id > 0, 'invalid click sequence id: ' + id);
    assert(Number.isInteger(x) && Number.isInteger(y), 'invalid click coordinates');
    if (id <= lastId) {
      return 0;
    }
    lastId = id;
    const hits = mod._ui_click(x, y);
    assert(hits === 0 || hits === 1, 'unexpected UI click hit count: ' + hits);
    pending += hits;
    return hits;
  }

  function ensureCanvasReady() {
    if (!canvas) {
      canvas = document.querySelector('#game');
    }
    assert(canvas !== null, 'Missing #game canvas element');
    if (!pointerListenerAttached) {
      canvas.addEventListener('pointerdown', (e) => {
        if (!mod || !activeProgram) {
          return;
        }
        const r = canvas.getBoundingClientRect();
        if (!r || !(r.width > 0) || !(r.height > 0)) {
          return;
        }
        const id = ++sequence;
        const cx = Math.round(((e.clientX - r.left) * CANVAS_WIDTH) / r.width);
        const cy = Math.round(((e.clientY - r.top) * CANVAS_HEIGHT) / r.height);
        if (!Number.isInteger(cx) || !Number.isInteger(cy)) {
          return;
        }
        const hit = routeClick(id, cx, cy);
        const duplicate = routeClick(id, cx, cy);
        if (touchResolve) {
          const resolveFn = touchResolve;
          touchResolve = null;
          resolveFn({ hit, duplicate, trusted: Boolean(e.isTrusted), kind: String(e.pointerType), x: cx, y: cy });
        }
      });
      pointerListenerAttached = true;
    }
    return canvas;
  }

  async function dispatchRealTouch(label) {
    assert(typeof globalScope.signal === 'function', label + ': CDP signal binding unavailable');
    assert(touchResolve === null, label + ': overlapping touch dispatch');
    const t0 = now();
    let timer = null;
    let ev;
    try {
      ev = await new Promise((resolve, reject) => {
        timer = setTimeout(() => {
          touchResolve = null;
          reject(new Error(label + ': timed out waiting for CDP touch event (' + TOUCH_TIMEOUT_MS + 'ms)'));
        }, TOUCH_TIMEOUT_MS);
        touchResolve = (payload) => {
          clearTimeout(timer);
          timer = null;
          resolve(payload);
        };
        try {
          globalScope.signal('touch');
        } catch (err) {
          clearTimeout(timer);
          timer = null;
          touchResolve = null;
          reject(err);
        }
      });
    } finally {
      if (timer !== null) {
        clearTimeout(timer);
      }
      touchResolve = null;
    }
    assert(
      ev.hit === 1 && ev.duplicate === 0 && ev.trusted === true && ev.kind === 'touch',
      label + ': invalid touch event ' + JSON.stringify(ev),
    );
    const rec = { label, ...ev, dispatchMs: Number((now() - t0).toFixed(3)) };
    trace.touches.push(rec);
    return rec;
  }

  function advanceToTick(targetTick, syntheticClicks = 0) {
    assert(Number.isSafeInteger(targetTick), 'invalid targetTick: ' + targetTick);
    assert(
      Number.isInteger(syntheticClicks) && syntheticClicks >= 0 && syntheticClicks <= MAX_SYNTHETIC_CLICKS,
      'invalid syntheticClicks: ' + syntheticClicks,
    );
    const curTick = mod._nova_read(0);
    assert(targetTick > curTick, 'non-monotonic tick ' + targetTick + ' <= ' + curTick);
    assert(targetTick - curTick <= MAX_TICK_DELTA, 'tick jump exceeds bound: ' + (targetTick - curTick));
    for (let step = curTick + 1; step <= targetTick; ++step) {
      if (step === targetTick) {
        for (let i = 0; i < syntheticClicks; ++i) {
          assert(routeClick(++sequence) === 1, 'synthetic click missed button');
        }
      }
      const clicks = pending;
      pending = 0;
      const rc = mod._nova_step(step, clicks);
      assert(rc === 0, 'nova_step(' + step + ', ' + clicks + ') failed with ' + rc);
      assert(mod._nova_read(0) === step, 'script tick mismatch after step ' + step);
    }
  }

  function assertFields(label, frame, expected) {
    for (const [k, v] of Object.entries(expected)) {
      assert(frame[k] === v, label + ': expected ' + k + '=' + v + ', got ' + frame[k] + ' in ' + JSON.stringify(frame));
    }
  }

  function loadScriptOnce(src) {
    assertSafeAssetUrl(src);
    assert(!scriptLoaded, 'Refusing duplicate script load for ' + src);
    assert(document && document.head, 'Missing document.head for loading ' + src);
    scriptLoaded = true;
    return new Promise((resolve, reject) => {
      const script = document.createElement('script');
      let settled = false;
      const timer = setTimeout(() => {
        if (settled) {
          return;
        }
        settled = true;
        script.onload = null;
        script.onerror = null;
        reject(new Error('Timed out loading ' + src + ' (' + SCRIPT_LOAD_TIMEOUT_MS + 'ms)'));
      }, SCRIPT_LOAD_TIMEOUT_MS);
      script.onload = () => {
        if (settled) {
          return;
        }
        settled = true;
        clearTimeout(timer);
        resolve();
      };
      script.onerror = () => {
        if (settled) {
          return;
        }
        settled = true;
        clearTimeout(timer);
        reject(new Error('Failed to load ' + src));
      };
      script.src = src;
      document.head.append(script);
    });
  }

  async function runC41Swap() {
    assert(!running, 'runC41Swap is already running');
    running = true;
    try {
      const gameCanvas = ensureCanvasReady();
      assert(
        typeof globalScope.NovaHostBridge === 'object' &&
        globalScope.NovaHostBridge !== null &&
        typeof globalScope.NovaHostBridge.probeHost === 'function',
        'NovaHostBridge.probeHost unavailable',
      );
      const probe = globalScope.NovaHostBridge.probeHost({ createCanvas: () => gameCanvas });
      const caps = probe && probe.capabilities ? probe.capabilities : null;
      assert(caps && caps.webgl2, 'WebGL2 unavailable');
      gl = gameCanvas.getContext('webgl2');
      assert(gl !== null && typeof gl.readPixels === 'function', 'WebGL2RenderingContext unavailable');
      if (typeof WebGL2RenderingContext === 'function') {
        assert(gl instanceof WebGL2RenderingContext, 'WebGL2RenderingContext unavailable');
      }
      trace.device = {
        userAgent: navigator.userAgent,
        renderer: caps.webglRenderer,
        version: caps.webglVersion,
        hostApi: caps.hasSystemInfo,
        wxWasm: caps.wxWebAssembly,
      };

      // Load sealed C41.js (which loads sealed C41.wasm) strictly once.
      await loadScriptOnce('C41.js');
      assert(typeof globalScope.Nova === 'function', 'C41.js did not expose global Nova factory');

      mod = await globalScope.Nova({ canvas: gameCanvas });
      assertModuleExports(mod);
      const originalMod = mod;
      assert(mod._boot() === 0, 'C41 _boot failed');
      assert(mod._ui_init() === 1, 'C41 _ui_init failed');
      assert(mod._active_bytes() > 0, 'Foundation allocation missing');
      trace.memory.push(sampleMemory('boot'));

      const manifestA = parseJsonStrict(await fetchBytes('A.json'), 'A.json');
      const manifestB = parseJsonStrict(await fetchBytes('B.json'), 'B.json');
      const { progA, progB } = validateManifests(manifestA, manifestB);

      // Phase 1: Load and run A (A.nvprog).
      await restoreLoad('load_A_initial', 'A.nvprog', progA, 0);
      const fA0 = renderAndVerifyFrame('A_initial', 'a_initial');
      assertFields('A_initial', fA0, {
        program: 'A', tick: 0, score: 0, x: 360, y: 640, actions: 0, events: 0, totalEvents: 0, text: '得分 0',
      });
      await nextFrame();
      // Verify miss outside button is ignored.
      assert(routeClick(++sequence, 12, 12) === 0, 'outside click should miss button');
      await dispatchRealTouch('A_touch_1');
      advanceToTick(1);
      const fA1 = renderAndVerifyFrame('A_tick1_touch', 'a_after_touch');
      assertFields('A_tick1_touch', fA1, {
        program: 'A', tick: 1, score: 10, x: 376, y: 640, actions: 1, events: 1, totalEvents: 1, text: '得分 10',
      });
      assert(fA1.hudHash !== fA0.hudHash, 'A HUD pixels did not update after score change');
      await nextFrame();

      // Phase 2: Reject corrupted envelope & bad magic while A is active; verify A continues.
      await restoreLoad('reject_B_bad_envelope', 'B_bad_envelope.nvprog', progB, -66);
      await restoreLoad('reject_B_bad_magic', 'B_bad_magic.nvprog', progB, -60);
      advanceToTick(2, 1);
      const fA2 = renderAndVerifyFrame('A_tick2_after_bad_envelope');
      assertFields('A_tick2_after_bad_envelope', fA2, {
        program: 'A', tick: 2, score: 20, x: 392, y: 640, actions: 2, events: 1, totalEvents: 2, text: '得分 20',
      });

      // Phase 3: Reject wrong binding digest & altered module hash while A is active; verify A continues.
      await restoreLoad('reject_B_bad_binding', 'B_bad_binding.nvprog', progB, -65);
      await restoreLoad('reject_B_altered_modhash', 'B_altered_modhash.nvprog', progB, -67);
      advanceToTick(3, 1);
      const fA3 = renderAndVerifyFrame('A_tick3_after_bad_binding');
      assertFields('A_tick3_after_bad_binding', fA3, {
        program: 'A', tick: 3, score: 30, x: 408, y: 640, actions: 3, events: 1, totalEvents: 3, text: '得分 30',
      });

      // Phase 4: Hot-swap to B (B.nvprog) in same page, same GL context, same C41 WASM instance.
      await restoreLoad('swap_to_B', 'B.nvprog', progB, 0);
      const fB0 = renderAndVerifyFrame('B_initial', 'b_initial');
      assertFields('B_initial', fB0, {
        program: 'B', tick: 0, score: 0, x: 360, y: 640, actions: 0, events: 0, totalEvents: 0, text: '充能 0',
      });
      assert(fB0.hudHash !== fA0.hudHash, 'B HUD text should visually differ from A HUD text');
      await nextFrame();

      // Tick 1: Real CDP touch on B -> base click (+25 score, x=336, y=660, 1 event).
      await dispatchRealTouch('B_touch_1');
      advanceToTick(1);
      const fB1 = renderAndVerifyFrame('B_tick1_base', 'b_active');
      assertFields('B_tick1_base', fB1, {
        program: 'B', tick: 1, score: 25, x: 336, y: 660, actions: 1, events: 1, totalEvents: 1, text: '充能 25',
      });
      assert(fB1.hudHash !== fB0.hudHash, 'B HUD pixels did not update after touch');
      // Confirm old A position (376, 640) is background now.
      assert(isBgPixel(readPixels(376, 640)), 'stale sprite pixel at A position');
      await nextFrame();

      // Tick 2: Combo click (within 2 ticks -> +50 score, x=312, y=680, 2 events).
      advanceToTick(2, 1);
      const fB2 = renderAndVerifyFrame('B_tick2_combo');
      assertFields('B_tick2_combo', fB2, {
        program: 'B', tick: 2, score: 75, x: 312, y: 680, actions: 2, events: 2, totalEvents: 3, text: '充能 75',
      });

      // Tick 3: Combo + multi-click burst (2 clicks -> +50 + 15 = +65 -> score=140, x=288, y=700, 2 events).
      advanceToTick(3, 2);
      const fB3 = renderAndVerifyFrame('B_tick3_burst');
      assertFields('B_tick3_burst', fB3, {
        program: 'B', tick: 3, score: 140, x: 288, y: 700, actions: 4, events: 2, totalEvents: 5, text: '充能 140',
      });

      // Ticks 4..6: Idle ticks -> combo expires at tick 6 (>2 ticks since tick 3), y recovers 700 -> 692.
      advanceToTick(6, 0);
      const fB6 = renderAndVerifyFrame('B_tick6_expiry_recover');
      assertFields('B_tick6_expiry_recover', fB6, {
        program: 'B', tick: 6, score: 140, x: 288, y: 692, actions: 4, events: 0, totalEvents: 5, text: '充能 140',
      });

      // Tick 7: Post-expiry click -> non-combo base gain (+25 -> 165, x=264, y=712, 1 event).
      advanceToTick(7, 1);
      const fB7 = renderAndVerifyFrame('B_tick7_post_expiry');
      assertFields('B_tick7_post_expiry', fB7, {
        program: 'B', tick: 7, score: 165, x: 264, y: 712, actions: 5, events: 1, totalEvents: 6, text: '充能 165',
      });

      // Queue a stale click in B before swapping back to A to verify clean pending flush.
      assert(routeClick(++sequence) === 1, 'queue stale B click');
      assert(pending === 1, 'expected 1 pending click on B');

      // Phase 5: Hot-swap back to A (A.nvprog) & verify clean restoration.
      await restoreLoad('swap_back_to_A', 'A.nvprog', progA, 0);
      assert(pending === 0, 'pending clicks not flushed on swap back to A');
      const fAR0 = renderAndVerifyFrame('A_restored_initial', 'a_restored');
      assertFields('A_restored_initial', fAR0, {
        program: 'A', tick: 0, score: 0, x: 360, y: 640, actions: 0, events: 0, totalEvents: 0, text: '得分 0',
      });
      assert(fAR0.hudHash === fA0.hudHash, 'restored A initial HUD hash differs from original A initial');

      // Tick 1 idle: verify neither B state nor B stale queued click leaks into A.
      advanceToTick(1, 0);
      const fAR1 = renderAndVerifyFrame('A_restored_tick1_idle');
      assertFields('A_restored_tick1_idle', fAR1, {
        program: 'A', tick: 1, score: 0, x: 360, y: 640, actions: 0, events: 0, totalEvents: 0, text: '得分 0',
      });

      // Tick 2 real CDP touch: verify A rules execute cleanly (+10 score, x=376, y=640, 1 event).
      await dispatchRealTouch('A_restored_touch');
      advanceToTick(2);
      const fAR2 = renderAndVerifyFrame('A_restored_tick2_touch');
      assertFields('A_restored_tick2_touch', fAR2, {
        program: 'A', tick: 2, score: 10, x: 376, y: 640, actions: 1, events: 1, totalEvents: 1, text: '得分 10',
      });
      await nextFrame();

      // Phase 6: Single-instance, single-page, provenance & zero-leak checks.
      const navEntries = performance.getEntriesByType('navigation');
      trace.pageLoadCount = navEntries.length;
      assert(trace.pageLoadCount === 1, 'expected page_load_count == 1, got ' + trace.pageLoadCount);
      assert(mod === originalMod, 'WASM module instance changed');
      assert(gl === gameCanvas.getContext('webgl2'), 'WebGL2 context changed');
      trace.instances = 1;
      recordProvenance('pre_shutdown');
      trace.memory.push(sampleMemory('pre_shutdown'));

      assert(mod._nova_shutdown() === 0, 'C41 _nova_shutdown failed');
      trace.uiLiveGeometries = mod._ui_close();
      assert(trace.uiLiveGeometries === 0, 'RmlUi geometry leak: ' + trace.uiLiveGeometries);
      checkGL('shutdown');
      trace.leaks = mod._release_graphics();
      assert(trace.leaks === 0, 'Foundation/graphics leak: ' + trace.leaks);
      return trace;
    } finally {
      touchResolve = null;
      running = false;
    }
  }

  runC41Swap._helpers = Object.freeze({
    assertSafeAssetUrl,
    assertSafeText,
    parseJsonStrict,
    validateManifests,
  });

  globalScope.runC41Swap = runC41Swap;
})(typeof window !== 'undefined' ? window : globalThis);
