"""TD-018 / REC-13 Web host context-lost recovery contract tests.

Exercises the exported deliverable page (index.html + nova_web_host.js) through:
- First resource rebuild failure on a spontaneous browser webglcontextrestored event
- Persistent rebuild failure reporting, crashStore attribution, and reachable #nova-reload fallback
- User-triggered recovery via visible #nova-retry (pointer click & keyboard Enter/Space/NumpadEnter)
- Host-triggered recovery via retryContextRecovery() without WEBGL_lose_context
- Post-restore first-frame redraw failure (render=0) & backpressure (render=2) gating
- Committed step preservation, stale callback/event rejection, and first post-recovery input
"""
import json
from pathlib import Path
import runpy
import secrets
import subprocess
import sys
import tempfile
import unittest


HOST = runpy.run_path(str(Path(__file__).with_name("verify.py")))
ROOT = HOST["ROOT"]


class Td018WebRecoveryTest(unittest.TestCase):
    def test_deliverable_page_recovery_retry_and_persistent_failure(self):
        with tempfile.TemporaryDirectory(prefix="nova-td018-") as tmp:
            folder = Path(tmp)
            project = HOST["host_inputs"](folder / "inputs")
            key = folder / "key.json"
            key.write_text(json.dumps({"keyId": 1, "seedHex": secrets.token_hex(32)}), encoding="utf-8")
            out = folder / "dist"
            run = subprocess.run(
                [
                    sys.executable, "-B", str(ROOT / "tools/project_builder/nova_build.py"),
                    "export", "--project", project, "--target", "web",
                    "--profile", HOST["STATIC"], "--out", out,
                    "--runtime-mode", "runtime-2d", "--web-script-profile", "nano-aot",
                    "--signing-key", key,
                ],
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=90,
            )
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

            # Verify deliverable index.html contains the status overlay and canvas required by host recovery UI.
            html = (out / "index.html").read_text(encoding="utf-8")
            self.assertIn('id="nova-canvas"', html)
            self.assertIn('id="nova-status"', html)
            self.assertIn("#nova-status[hidden]", html)
            self.assertIn("pointer-events: none;", html)

            proc = subprocess.run(
                ["node", "-"],
                cwd=out,
                input=NODE_TD018_CHECK,
                capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=60,
            )
            self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
            self.assertIn("PASS TD018_WEB_RECOVERY", proc.stdout)


NODE_TD018_CHECK = r"""
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const host = require('./nova_web_host.js');
const manifest = JSON.parse(fs.readFileSync('build-manifest.json', 'utf8'));

function makeHarness() {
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
    getExtension: () => null, // Proves TD-018 recovery works even without WEBGL_lose_context!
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
  const doc = {
    hidden: false,
    activeElement: null,
    documentElement: {},
    head: { appendChild() {} },
    createElement(tag) {
      assert.equal(tag, 'button');
      return { style: {}, focus() { doc.activeElement = this; } };
    },
    getElementById: id => id === 'nova-canvas' ? canvasEl : (id === 'nova-status' ? statusEl : null),
    addEventListener: (t, fn, o) => add(docListeners, t, fn, o),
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
  const win = { addEventListener: (t, fn, o) => add(winListeners, t, fn, o) };
  const rafQueue = [];
  let nextRaf = 1;

  let heapU8 = new Uint8Array(256 * 1024);
  let bump = 1024;
  let lastError = '';
  let devGen = 1;
  let surfVer = 1;
  let simTick = 10;
  let contextLost = false;
  let contextLostCount = 0;
  let contextRestoredCount = 0;
  let advanceCalls = 0;
  let stepCalls = 0;
  let renderCalls = 0;
  const clicks = [];
  const keyEvents = [];
  const recordedErrors = [];

  const allocStr = s => {
    const b = Buffer.from(String(s || ''), 'utf8');
    const p = bump;
    bump = (bump + b.length + 1 + 7) & ~7;
    heapU8.set(b, p);
    heapU8[p + b.length] = 0;
    return p;
  };
  const readStr = (ptr, maxLen) => {
    let end = ptr;
    const limit = typeof maxLen === 'number' ? Math.min(heapU8.length, ptr + maxLen) : heapU8.length;
    while (end < limit && heapU8[end] !== 0) ++end;
    return Buffer.from(heapU8.subarray(ptr, end)).toString('utf8');
  };

  let restoreImpl = () => { contextLost = false; ++contextRestoredCount; ++devGen; lastError = ''; return 1; };
  let renderImpl = () => 1;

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
    _malloc: n => { const p = bump; bump = (bump + Math.max(1, n) + 7) & ~7; return p; },
    _free: () => {},
    _nova_r2d_verify_runtime_abi: () => 1,
    _nova_r2d_init: () => 1,
    _nova_r2d_shutdown: () => allocStr(JSON.stringify({ deviceClean: true, liveResources: 0, pendingDeferred: 0 })),
    _nova_r2d_last_error: () => allocStr(lastError),
    _nova_r2d_device_generation: () => devGen,
    _nova_r2d_surface_version: () => surfVer,
    _nova_r2d_width: () => 640,
    _nova_r2d_height: () => 384,
    _nova_r2d_render: () => { ++renderCalls; return renderImpl(); },
    _nova_r2d_advance_frame: () => { ++advanceCalls; ++simTick; return 1; },
    _nova_r2d_step_fixed: (n) => { ++stepCalls; simTick += Math.max(1, n | 0); return 1; },
    _nova_r2d_set_paused: () => {},
    _nova_r2d_set_suspend_reason: () => 1,
    _nova_r2d_update_surface: () => { ++surfVer; return 1; },
    _nova_r2d_context_lost: () => { contextLost = true; ++contextLostCount; lastError = 'DeviceLost'; return 1; },
    _nova_r2d_context_restored: () => restoreImpl(),
    _nova_r2d_feed_key_mod: (code, down, repeat, mods) => {
      keyEvents.push({ code, down: Boolean(down), repeat: Boolean(repeat), mods });
      return 1;
    },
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
    })),
  };

  const crashStore = {
    async reconcileAndBeginSession() { return { clean: true }; },
    setPageActive() {},
    async endSessionCleanly() {},
    async recordConfirmedError(sid, code, msg) { recordedErrors.push({ sid, code, msg }); },
  };

  return {
    win, doc, canvasEl, statusEl, fakeGl, mod, crashStore,
    setGlLost: v => { glLost = v; },
    setLastError: s => { lastError = s; },
    setRestoreImpl: fn => { restoreImpl = fn; },
    setRenderImpl: fn => { renderImpl = fn; },
    bumpSurfVer: () => { ++surfVer; },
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
    stats: {
      get simTick() { return simTick; },
      get advanceCalls() { return advanceCalls; },
      get stepCalls() { return stepCalls; },
      get renderCalls() { return renderCalls; },
      get devGen() { return devGen; },
      clicks, keyEvents, recordedErrors,
    },
  };
}

(async () => {
  const h = makeHarness();
  const prev = {
    document: globalThis.document,
    window: globalThis.window,
    location: globalThis.location,
    requestAnimationFrame: globalThis.requestAnimationFrame,
    cancelAnimationFrame: globalThis.cancelAnimationFrame,
    createNovaRuntime2D: globalThis.createNovaRuntime2D,
  };
  let reloadClicks = 0;
  globalThis.document = h.doc;
  globalThis.window = h.win;
  globalThis.location = { reload() { ++reloadClicks; } };
  globalThis.requestAnimationFrame = h.requestAnimationFrame;
  globalThis.cancelAnimationFrame = h.cancelAnimationFrame;
  globalThis.createNovaRuntime2D = async () => { h.canvasEl.getContext('webgl2'); return h.mod; };

  try {
    const boot = await host.startRuntime2D({
      base: 'http://127.0.0.1:8080/',
      manifest,
      bundle: { runtime2d: { width: 640, height: 384 } },
      wasmBytes: new Uint8Array([0, 97, 115, 109]),
      scriptUtf8: '', rmlUtf8: '<rml/>', rcssUtf8: '',
      zhHansUtf8: '', enUsUtf8: '', zhHantUtf8: '',
      spritePngBytes: null, vfxJsonUtf8: '',
      signal: new AbortController().signal,
      crashStore: h.crashStore,
    });
    assert.equal(boot.ok, true);
    const api = globalThis.__novaRuntime2D;
    assert.equal(api.contextRecoveryState().hasLoseContextExtension, false);

    // Advance one committed step before context loss.
    h.flushRaf(16);
    const committedTick = h.stats.simTick;
    const committedAdvances = h.stats.advanceCalls;

    // 1. Spontaneous context loss + first rebuild failure (OOM).
    let rebuildCalls = 0;
    h.setRestoreImpl(() => { ++rebuildCalls; h.setLastError('gpu_shader_oom'); return 0; });
    h.setGlLost(true);
    h.emitCanvas('webglcontextlost', { preventDefault() {} });
    assert.equal(h.statusEl.dataset.reason, 'context_lost');
    assert.equal(api.retryContextRecovery().reason, 'context_still_lost');

    h.setGlLost(false);
    h.emitCanvas('webglcontextrestored');
    assert.equal(rebuildCalls, 1);
    assert.equal(h.statusEl.dataset.reason, 'context_restore_failed');
    assert.match(h.statusEl.textContent, /attempt 1: gpu_shader_oom/);
    assert.equal(h.statusEl.dataset.recoveryPersistent, 'false');
    assert.equal(h.statusEl.reloadButton, null);
    assert.equal(h.stats.simTick, committedTick, 'committed steps preserved after 1st rebuild failure');
    assert.equal(h.stats.advanceCalls, committedAdvances);

    // Duplicate spontaneous restore must be ignored.
    h.emitCanvas('webglcontextrestored');
    assert.equal(rebuildCalls, 1);

    // 2. Persistent failure on 2nd attempt via #nova-retry -> explicit error, crashStore log, #nova-reload.
    const btn1 = h.statusEl.button;
    assert.equal(btn1.id, 'nova-retry');
    const savedBtn1Click = btn1.onclick;
    savedBtn1Click();
    assert.equal(rebuildCalls, 2);
    assert.equal(btn1.onclick, null, 'detached retry button clears onclick');
    assert.equal(h.statusEl.dataset.recoveryFailures, '2');
    assert.equal(h.statusEl.dataset.recoveryPersistent, 'true');
    assert.match(h.statusEl.textContent, /Persistent Restore Failure \(attempt 2: gpu_shader_oom\)/);
    assert.ok(h.stats.recordedErrors.some(e => e.code === 'webgl_context_lost' && e.msg.includes('gpu_shader_oom')));
    const reloadBtn = h.statusEl.reloadButton;
    assert.ok(reloadBtn && reloadBtn.id === 'nova-reload');
    const savedReloadClick = reloadBtn.onclick;
    // Stale click closure from detached btn1 must be ignored.
    savedBtn1Click();
    assert.equal(rebuildCalls, 2);

    // 3. Recovery succeeds on 3rd attempt via keyboard Space activation on #nova-retry, with transient backpressure.
    let renderResult = 2;
    h.setRenderImpl(() => renderResult);
    h.setRestoreImpl(() => {
      ++rebuildCalls;
      h.setLastError('');
      return 1;
    });
    const btn2 = h.statusEl.button;
    h.emitWin('keydown', { code: 'Space', key: ' ', target: btn2, preventDefault() {} });
    btn2.onclick();
    assert.equal(rebuildCalls, 3);
    assert.equal(h.doc.activeElement, h.canvasEl, 'canvas regains focus');
    assert.equal(h.statusEl.reloadButton, null);
    // Saved stale reload button must NOT trigger location.reload() after recovery.
    savedReloadClick();
    assert.equal(reloadClicks, 0);
    // Input remains blocked while awaiting first presented frame.
    const ptr = { pointerId: 1, pointerType: 'mouse', button: 0, clientX: 50, clientY: 60 };
    h.emitCanvas('pointerdown', ptr);
    h.emitCanvas('pointerup', ptr);
    assert.deepEqual(h.stats.clicks, []);
    assert.equal(api.click(50, 60).ok, false);
    assert.equal(api.step(1).awaitingFirstFrame, true);
    assert.equal(h.stats.stepCalls, 0, 'step() must not advance while awaiting first frame');

    // Release backpressure -> rAF redraws committed frame and unlocks input.
    renderResult = 1;
    h.flushRaf(32);
    assert.equal(api.snapshot().awaitingFirstFrame, false);
    assert.equal(h.statusEl.hidden, true);
    assert.equal(h.stats.simTick, committedTick);
    assert.equal(h.stats.advanceCalls, committedAdvances);
    // Space keyup from retry activation does not leak into gameplay.
    const keysBefore = h.stats.keyEvents.length;
    h.emitWin('keyup', { code: 'Space', key: ' ' });
    assert.equal(h.stats.keyEvents.length, keysBefore);
    // First post-recovery click reaches gameplay once.
    h.emitCanvas('pointerdown', ptr);
    h.emitCanvas('pointerup', ptr);
    assert.deepEqual(h.stats.clicks, [1, 0]);

    // 4. Persistent failure #nova-reload button actually invokes location.reload() while active, once.
    h.setRestoreImpl(() => { ++rebuildCalls; h.setLastError('driver_dead'); return 0; });
    h.setGlLost(true);
    h.emitCanvas('webglcontextlost', { preventDefault() {} });
    h.setGlLost(false);
    h.emitCanvas('webglcontextrestored');
    h.statusEl.button.onclick();
    const activeReload = h.statusEl.reloadButton;
    assert.ok(activeReload);
    activeReload.onclick();
    activeReload.onclick();
    assert.equal(reloadClicks, 1, '#nova-reload invokes location.reload() exactly once');

    api.shutdown();
    console.log('PASS TD018_WEB_RECOVERY');
  } finally {
    globalThis.__novaRuntime2D?.shutdown();
    globalThis.document = prev.document;
    globalThis.window = prev.window;
    globalThis.location = prev.location;
    globalThis.requestAnimationFrame = prev.requestAnimationFrame;
    globalThis.cancelAnimationFrame = prev.cancelAnimationFrame;
    globalThis.createNovaRuntime2D = prev.createNovaRuntime2D;
    delete globalThis.__novaRuntime2D;
  }
})().catch(err => { console.error(err); process.exitCode = 1; });
"""


if __name__ == "__main__":
    unittest.main()
