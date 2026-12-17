// Web runtime host for P0-5 Tier A (Standalone Nano AOT) and Tier B (C40-NoFusion-Oz .nvprog).
// Loads the tier's real Emscripten JS+WASM and optional .nvprog bundle.

function bytesToBase64(bytes) {
  let bin = '';
  const chunk = 0x8000;
  for (let i = 0; i < bytes.length; i += chunk) {
    bin += String.fromCharCode.apply(null, bytes.subarray(i, i + chunk));
  }
  return btoa(bin);
}

async function sha256Hex(bytes) {
  const hash = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
  return Array.from(hash, (b) => b.toString(16).padStart(2, '0')).join('');
}

function allocUtf8(mod, text) {
  const len = mod.lengthBytesUTF8(text);
  const ptr = mod._malloc(len + 1);
  if (!ptr) throw new Error('wasm_oom');
  mod.stringToUTF8(text, ptr, len + 1);
  return { ptr, len };
}

function loadClassicScript(url) {
  return new Promise((resolve, reject) => {
    const s = document.createElement('script');
    s.src = url;
    s.onload = resolve;
    s.onerror = () => reject(new Error('Failed to load script ' + url));
    document.head.appendChild(s);
  });
}

async function fetchBytes(url) {
  const resp = await fetch(url, { cache: 'no-store' });
  if (!resp.ok) throw new Error(`HTTP ${resp.status} for ${url}`);
  return new Uint8Array(await resp.arrayBuffer());
}

async function boot() {
  const params = new URLSearchParams(window.location.search);
  const tier = params.get('tier') || 'tier_a';
  const jsFile = tier === 'tier_b' ? './nova_budget_2d_nvprog.js' : './nova_budget_2d_aot.js';
  const wasmFile = tier === 'tier_b' ? './nova_budget_2d_nvprog.wasm' : './nova_budget_2d_aot.wasm';
  const factoryName = tier === 'tier_b' ? 'createNovaBudget2DNvprog' : 'createNovaBudget2DAot';

  await loadClassicScript(jsFile);
  const factory = globalThis[factoryName];
  if (typeof factory !== 'function') {
    throw new Error('Missing factory ' + factoryName);
  }
  const wasmBytes = await fetchBytes(wasmFile);
  const t0 = performance.now();
  const mod = await factory({ wasmBinary: wasmBytes });
  const instantiateMs = Number((performance.now() - t0).toFixed(3));

  const glCanvas = document.getElementById('nova-canvas');
  const presentCanvas = document.getElementById('nova-present');
  const width = glCanvas.width || 640;
  const height = glCanvas.height || 384;

  const sel = allocUtf8(mod, '#nova-canvas');
  let initOk = 0;
  try {
    initOk = mod._nova_b2d_init(sel.ptr, width, height, 1.0);
  } finally {
    mod._free(sel.ptr);
  }
  if (!initOk) {
    throw new Error('nova_b2d_init failed: ' + mod.UTF8ToString(mod._nova_b2d_last_error()));
  }

  let initialLoadRc = 0;
  let initialLoadMs = 0;
  if (tier === 'tier_b') {
    const aBytes = await fetchBytes('./A.nvprog');
    const ptr = mod._malloc(aBytes.length);
    if (!ptr) throw new Error('wasm_oom');
    try {
      mod.HEAPU8.set(aBytes, ptr);
      const lt0 = performance.now();
      initialLoadRc = mod._nova_b2d_load_nvprog(ptr, aBytes.length);
      initialLoadMs = Number((performance.now() - lt0).toFixed(3));
    } finally {
      mod._free(ptr);
    }
    if (initialLoadRc !== 0) {
      throw new Error('initial A.nvprog load failed rc=' + initialLoadRc);
    }
  }

  function snapshot() {
    return JSON.parse(mod.UTF8ToString(mod._nova_b2d_snapshot_json()));
  }

  window.__novaBudget = {
    ok: true,
    tier,
    instantiateMs,
    initialLoadMs,
    snapshot,
    step(count, moveDir = 0, moveY = 0, actionPressed = 0) {
      const ok = mod._nova_b2d_step(count, moveDir, moveY, actionPressed ? 1 : 0);
      if (!ok) throw new Error('step failed: ' + mod.UTF8ToString(mod._nova_b2d_last_error()));
      return snapshot();
    },
    clickButton(which, times = 1) {
      const hits = mod._nova_b2d_click_button(which, times);
      if (hits < 0) throw new Error('click_button failed: ' + mod.UTF8ToString(mod._nova_b2d_last_error()));
      return hits;
    },
    restart() {
      const ok = mod._nova_b2d_restart();
      if (!ok) throw new Error('restart failed');
      return snapshot();
    },
    triggerPanic() {
      return mod._nova_b2d_trigger_panic();
    },
    async loadNvprogUrl(url) {
      const bytes = await fetchBytes(url);
      const ptr = mod._malloc(bytes.length);
      if (!ptr) throw new Error('wasm_oom');
      try {
        mod.HEAPU8.set(bytes, ptr);
        const tStart = performance.now();
        const rc = mod._nova_b2d_load_nvprog(ptr, bytes.length);
        const ms = Number((performance.now() - tStart).toFixed(3));
        return { rc, ms, bytes: bytes.length, snapshot: snapshot() };
      } finally {
        mod._free(ptr);
      }
    },
    render() {
      const ok = mod._nova_b2d_render();
      if (!ok) throw new Error('render failed: ' + mod.UTF8ToString(mod._nova_b2d_last_error()));
      return snapshot();
    },
    async readbackRgba() {
      const ptr = mod._nova_b2d_readback_rgba();
      if (!ptr) throw new Error('readback_rgba failed');
      const w = mod._nova_b2d_width();
      const h = mod._nova_b2d_height();
      const rgba = mod.HEAPU8.slice(ptr, ptr + w * h * 4);
      const ctx2d = presentCanvas.getContext('2d');
      if (ctx2d) {
        const img = new ImageData(new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength), w, h);
        ctx2d.putImageData(img, 0, 0);
      }
      return {
        width: w,
        height: h,
        sha256: await sha256Hex(rgba),
        rgbaBase64: bytesToBase64(rgba),
      };
    },
    shutdown() {
      return JSON.parse(mod.UTF8ToString(mod._nova_b2d_shutdown()));
    },
  };
  window.__novaBudgetReady = { ok: true, tier, instantiateMs, initialLoadMs };
}

boot().catch((err) => {
  window.__novaBudgetReady = { ok: false, error: err && err.stack ? err.stack : String(err) };
});
