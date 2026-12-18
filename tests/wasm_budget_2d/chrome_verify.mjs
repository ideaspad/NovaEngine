// Headless Chrome WebGL2 CDP verifier for P0-5 Tier A (Nano AOT) and Tier B (C40-NoFusion-Oz .nvprog).
// Verifies:
//   1. Chinese RmlUi 6.1 rendering (WebCanvasGlyphRasterizer + non-bg pixels in every HUD box + 0 overflow)
//   2. Universal fixed-step clock + VFX2D (particles + ribbon trail)
//   3. GPU RGBA8 pixel readback (initial != active, initial == restarted 0 diff) + panic containment
//   4. Tier B single-page-load (pageLoadCount == 1) dynamic A -> B hot-swap + 4 negative .nvprog rejections
//   5. Zero GL errors, zero RHI live/pending leaks, zero Foundation HeapAllocator leaks.

import assert from 'node:assert/strict';
import { spawn } from 'node:child_process';
import { once } from 'node:events';
import { mkdirSync, readFileSync, statSync, writeFileSync } from 'node:fs';
import { createServer } from 'node:http';
import { extname, normalize, resolve } from 'node:path';
import { setTimeout as sleep } from 'node:timers/promises';

function parseArgs(argv) {
  const opts = {};
  for (let i = 2; i < argv.length; ++i) {
    const k = argv[i];
    if (!k.startsWith('--')) throw new Error(`Unexpected arg: ${k}`);
    const name = k.slice(2);
    const val = argv[++i];
    if (val === undefined) throw new Error(`Missing value for --${name}`);
    opts[name] = val;
  }
  return opts;
}

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.mjs': 'text/javascript; charset=utf-8',
  '.wasm': 'application/wasm',
  '.nvprog': 'application/octet-stream',
  '.json': 'application/json; charset=utf-8',
};

function startStaticServer(rootDir) {
  const root = resolve(rootDir);
  const requests = [];
  const server = createServer((req, res) => {
    try {
      const cleanUrl = (req.url || '/').split('?')[0];
      requests.push(cleanUrl);
      const rel = cleanUrl === '/' ? 'host.html' : cleanUrl.replace(/^\/+/, '');
      const norm = normalize(rel);
      if (norm.startsWith('..') || norm.includes('..\\') || norm.includes('../')) {
        res.writeHead(403).end('forbidden');
        return;
      }
      const fullPath = resolve(root, norm);
      if (!fullPath.startsWith(root) || !statSync(fullPath).isFile()) {
        res.writeHead(404).end('not found');
        return;
      }
      const body = readFileSync(fullPath);
      const mime = MIME_TYPES[extname(fullPath).toLowerCase()] || 'application/octet-stream';
      res.writeHead(200, { 'Content-Type': mime, 'Cache-Control': 'no-store' });
      res.end(body);
    } catch {
      res.writeHead(404).end('not found');
    }
  });
  return { server, requests };
}

async function runChromeSession({ chromeExe, profileDir, url, timeoutMs = 90000, run }) {
  mkdirSync(profileDir, { recursive: true });
  const args = [
    '--headless=new',
    '--enable-webgl',
    '--ignore-gpu-blocklist',
    '--no-first-run',
    '--no-default-browser-check',
    '--disable-background-networking',
    '--disable-extensions',
    '--remote-debugging-port=0',
    '--user-data-dir=' + resolve(profileDir),
    'about:blank',
  ];
  const child = spawn(chromeExe, args, { stdio: ['ignore', 'ignore', 'pipe'] });
  const closed = once(child, 'exit');
  const timer = setTimeout(() => {
    try { child.kill(); } catch {}
  }, timeoutMs);

  let socket;
  const consoleErrors = [];
  const exceptions = [];
  try {
    const wsUri = await new Promise((ok, fail) => {
      let stderrLog = '';
      child.stderr.on('data', (chunk) => {
        stderrLog += chunk.toString('utf8');
        const m = stderrLog.match(/DevTools listening on (ws:\/\/[^\s]+)\s/);
        if (m) ok(m[1]);
      });
      child.once('exit', (code) => fail(new Error(`Chrome exited early (code=${code}): ${stderrLog.slice(-1000)}`)));
    });

    socket = new WebSocket(wsUri);
    await once(socket, 'open');

    let nextId = 0;
    const pending = new Map();
    socket.onmessage = (ev) => {
      const msg = JSON.parse(ev.data);
      if (msg.id !== undefined) {
        const entry = pending.get(msg.id);
        if (!entry) return;
        pending.delete(msg.id);
        if (msg.error) entry.fail(new Error(`CDP error ${msg.error.code}: ${msg.error.message}`));
        else entry.ok(msg.result);
        return;
      }
      if (msg.method === 'Runtime.exceptionThrown') {
        const d = msg.params?.exceptionDetails;
        exceptions.push(d?.exception?.description || d?.text || 'Runtime.exceptionThrown');
      } else if (msg.method === 'Runtime.consoleAPICalled' && msg.params?.type === 'error') {
        const txt = (msg.params.args || []).map((a) => a.value ?? a.description ?? '').join(' ');
        consoleErrors.push(txt);
      }
    };
    socket.onclose = () => {
      for (const { fail } of pending.values()) fail(new Error('DevTools socket closed unexpectedly'));
    };

    function send(method, params = {}, sessionId) {
      return new Promise((ok, fail) => {
        const id = ++nextId;
        pending.set(id, { ok, fail });
        socket.send(JSON.stringify({ id, method, params, sessionId }));
      });
    }

    const versionInfo = await send('Browser.getVersion');
    const { targetId } = await send('Target.createTarget', { url });
    const { sessionId } = await send('Target.attachToTarget', { targetId, flatten: true });
    await send('Runtime.enable', {}, sessionId);

    async function evaluate(expression) {
      const res = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true }, sessionId);
      if (res.exceptionDetails) {
        throw new Error(res.exceptionDetails.exception?.description || res.exceptionDetails.text || 'Eval exception');
      }
      return res.result ? res.result.value : undefined;
    }

    let booted = false;
    for (let i = 0; i < 600; ++i) {
      if (await evaluate('Boolean(window.__novaBudgetReady)')) {
        booted = true;
        break;
      }
      await sleep(50);
    }
    if (!booted) throw new Error('Timed out waiting for window.__novaBudgetReady');
    const bootResult = await evaluate('window.__novaBudgetReady');
    assert.equal(bootResult.ok, true, `Boot failed: ${JSON.stringify(bootResult)}`);

    let output;
    try {
      output = await run({ evaluate, bootResult, versionInfo });
    } finally {
      await send('Browser.close').catch(() => {});
    }
    const [exitCode] = await closed;
    assert.equal(exitCode, 0, `Chrome exited with code ${exitCode}`);
    assert.equal(consoleErrors.length, 0, `Console errors: ${JSON.stringify(consoleErrors)}`);
    assert.equal(exceptions.length, 0, `Page exceptions: ${JSON.stringify(exceptions)}`);
    return { browser: versionInfo.product, bootResult, output };
  } finally {
    clearTimeout(timer);
    try { socket?.close(); } catch {}
    if (child.exitCode === null) {
      try { child.kill(); } catch {}
    }
  }
}

function diffRgbaBase64(b64A, b64B) {
  const a = Buffer.from(b64A, 'base64');
  const b = Buffer.from(b64B, 'base64');
  assert.equal(a.length, b.length, 'RGBA buffer length mismatch');
  let diffPixels = 0;
  let maxChannelDiff = 0;
  for (let i = 0; i < a.length; i += 4) {
    const dr = Math.abs(a[i] - b[i]);
    const dg = Math.abs(a[i + 1] - b[i + 1]);
    const db = Math.abs(a[i + 2] - b[i + 2]);
    const da = Math.abs(a[i + 3] - b[i + 3]);
    const m = Math.max(dr, dg, db, da);
    if (m > 0) {
      ++diffPixels;
      if (m > maxChannelDiff) maxChannelDiff = m;
    }
  }
  return { diffPixels, maxChannelDiff, totalPixels: a.length / 4 };
}

function countNonBgPixelsInRect(b64, width, height, rect, bgRgb) {
  const buf = Buffer.from(b64, 'base64');
  const x0 = Math.max(0, Math.min(width, rect.x));
  const y0 = Math.max(0, Math.min(height, rect.y));
  const x1 = Math.max(0, Math.min(width, rect.x + rect.width));
  const y1 = Math.max(0, Math.min(height, rect.y + rect.height));
  let count = 0;
  for (let y = y0; y < y1; ++y) {
    for (let x = x0; x < x1; ++x) {
      const idx = (y * width + x) * 4;
      const dist = Math.abs(buf[idx] - bgRgb[0]) + Math.abs(buf[idx + 1] - bgRgb[1]) + Math.abs(buf[idx + 2] - bgRgb[2]);
      if (dist > 18) ++count;
    }
  }
  return count;
}

function extractCanonicalWorld(snap) {
  return {
    levelId: snap.levelId,
    tick: snap.tick,
    score: snap.score,
    scoreDelta: snap.scoreDelta,
    playerX: snap.playerX,
    playerY: snap.playerY,
    playerVx: snap.playerVx,
    playerVy: snap.playerVy,
    boostClicks: snap.boostClicks,
    actionCount: snap.actionCount,
    lastBoostTick: snap.lastBoostTick,
    ruleId: snap.ruleId,
    activeObjects: snap.activeObjects,
    coinsCollected: snap.coinsCollected,
    gameOver: snap.gameOver,
    eventCount: snap.eventCount,
    worldKey: snap.worldKey,
    rngState: snap.rngState,
    stateChecksum: snap.stateChecksum,
    entities: snap.entities,
    simTick: snap.simTick,
    fixedStepEvents: snap.fixedStepEvents,
    scoreTextUtf8: snap.scoreTextUtf8,
    statusTextUtf8: snap.statusTextUtf8,
  };
}

async function main() {
  const opts = parseArgs(process.argv);
  const chromeExe = opts.chrome;
  const siteDir = opts['site-dir'];
  const tier = opts.tier;
  const profileBase = opts['profile-dir'];
  const reportPath = opts['report-json'];
  const framesDir = opts['frames-dir'] || null;
  if (framesDir) mkdirSync(framesDir, { recursive: true });

  const { server, requests } = startStaticServer(siteDir);
  await new Promise((ok) => server.listen(0, '127.0.0.1', ok));
  const { port } = server.address();
  const origin = `http://127.0.0.1:${port}`;
  const pageUrl = `${origin}/host.html?tier=${encodeURIComponent(tier)}`;

  try {
    // ---- Session 1: Uninterrupted Control Run + Chinese UI + Fixed-Step Clock + VFX2D + Restart + Panic (+ Tier B A->B Swap) ----
    const reqBeforeS1 = requests.length;
    const s1 = await runChromeSession({
      chromeExe,
      profileDir: resolve(profileBase, `${tier}_control`),
      url: pageUrl,
      run: async ({ evaluate }) => {
        return await evaluate(`(async () => {
          const b = window.__novaBudget;
          const check = (c, m) => { if (!c) throw new Error('ASSERT: ' + m); };
          const renderFrame = () => new Promise((resolve, reject) => {
            requestAnimationFrame(() => {
              try { resolve(b.render()); } catch (e) { reject(e); }
            });
          });

          const initSnap = await renderFrame();
          const initRb = await b.readbackRgba();
          check(initSnap.webgl2.isWebGL2 === true && initSnap.webgl2.glError === 0, 'WebGL2 init error');
          check(initSnap.tick === 0 && initSnap.score === 0 && initSnap.ruleId === 1, 'initial world state');
          check(initSnap.uiRasterizerBackend === 1, 'expected WebCanvasGlyphRasterizer (1), got ' + initSnap.uiRasterizerBackend);
          check(initSnap.uiGlyphsRasterized > 10, 'Chinese glyphs not rasterized: ' + initSnap.uiGlyphsRasterized);
          check(initSnap.titleUtf8 === '负载测量 Nova2D', 'Unexpected budget HUD title: ' + initSnap.titleUtf8);
          check(initSnap.renderStats.instancedDraws > 0 && initSnap.renderStats.meshDraws > 0,
            'Expected both instanced sprites and HUD meshes from Runtime2D');
          check(initSnap.domOverflowCount === 0, 'DOM overflow detected');
          check(initSnap.script.hasCompilerFrontend === false, 'compiler frontend must be false');
          check(initSnap.script.compilerEntryCount === 0 && initSnap.script.sourceReadCount === 0, 'compiler/source counts must be 0');

          // Run deterministic trajectory to checkpoint tick 12:
          // 4 right steps (hits coin 0 at x=112), double-click boost (same-tick dedup!), 4 down-right steps with action, 4 left steps.
          b.step(4, 1, 0, 0);
          const hits = b.clickButton(0, 2);
          check(hits === 2, 'boost double-click hits=' + hits);
          b.step(1, 1, 0, 0);
          b.step(3, 1, 1, 1);
          b.step(4, -1, 0, 0);
          const midSnap = await renderFrame();
          const midRb = await b.readbackRgba();
          check(midSnap.tick === 12, 'expected tick 12, got ' + midSnap.tick);
          check(midSnap.boostClicks === 1, 'same-tick dedup failed, boostClicks=' + midSnap.boostClicks);
          check(midSnap.score > 0 && midSnap.playerX !== 80, 'world did not advance');
          check(midSnap.simTick === 12 && midSnap.fixedStepEvents > 0, 'fixed-step clock/events did not advance');
          check(midSnap.vfxAliveParticles > 0 && midSnap.vfxTrailPoints > 0, 'VFX2D not active');
          check(midSnap.webgl2.glError === 0, 'glError at tick 12');

          // Continue uninterrupted control run to tick 16: click boost + 1 step right + 3 steps right/down with action
          b.clickButton(0, 1);
          b.step(1, 1, 0, 0);
          b.step(3, 1, -1, 1);
          const ctrlEndSnap = await renderFrame();
          const ctrlEndRb = await b.readbackRgba();
          check(ctrlEndSnap.tick === 16, 'expected tick 16, got ' + ctrlEndSnap.tick);
          check(ctrlEndSnap.webgl2.glError === 0, 'glError at tick 16');

          // Panic containment test: state checksum & score must remain unchanged after panic!
          const prePanicChecksum = ctrlEndSnap.stateChecksum;
          const panicRc = b.triggerPanic();
          check(panicRc === -20, 'expected panic rc -20, got ' + panicRc);
          const postPanicSnap = b.snapshot();
          check(postPanicSnap.stateChecksum === prePanicChecksum, 'panic corrupted world state');

          // Restart via Chinese UI button -> must return to exact initial pixel frame
          b.clickButton(1, 1);
          b.step(1, 0, 0, 0);
          const restartSnap = await renderFrame();
          const restartRb = await b.readbackRgba();
          check(restartSnap.tick === 0 && restartSnap.score === 0 && restartSnap.restartCount === 1, 'restart failed');
          check(restartSnap.webgl2.glError === 0, 'glError after restart');

          // Tier B only: single-page-load negative .nvprog rejection + dynamic A -> B hot-swap!
          let swapReport = null;
          if (b.tier === 'tier_b') {
            b.step(2, 1, 0, 1);
            const preNegSnap = b.snapshot();
            const rBadMagic = await b.loadNvprogUrl('./bad_magic.nvprog');
            const rCorrupt = await b.loadNvprogUrl('./corrupt_payload.nvprog');
            const rBadBind = await b.loadNvprogUrl('./bad_binding.nvprog');
            const rAltered = await b.loadNvprogUrl('./altered_modhash.nvprog');
            check(rBadMagic.rc === -60, 'bad_magic rc=' + rBadMagic.rc);
            check(rCorrupt.rc === -66, 'corrupt_payload rc=' + rCorrupt.rc);
            check(rBadBind.rc === -65, 'bad_binding rc=' + rBadBind.rc);
            check(rAltered.rc === -67, 'altered_modhash rc=' + rAltered.rc);

            // Active A must still run cleanly after all 4 rejected loads!
            const afterNegStep = b.step(1, 1, 0, 1);
            check(afterNegStep.ruleId === 1 && afterNegStep.score === preNegSnap.score + 10, 'Rule A broken after negative loads');

            // Hot-swap to independent B.nvprog (ZERO WASM recompile, same page!)
            const swapB = await b.loadNvprogUrl('./B.nvprog');
            check(swapB.rc === 0, 'B.nvprog load failed rc=' + swapB.rc);
            check(swapB.snapshot.ruleId === 2 && swapB.snapshot.scoreDelta === 17 && swapB.snapshot.levelId === 201, 'Rule B init mismatch');
            check(swapB.snapshot.script.swapCount === 1, 'swapCount=' + swapB.snapshot.script.swapCount);
            check(swapB.snapshot.script.compilerEntryCount === 0 && swapB.snapshot.script.sourceReadCount === 0, 'compiler/source count non-zero after swap');

            // Exercise Rule B (+17 action, +17 first boost, +25 combo second boost!)
            b.step(2, 1, 0, 1);
            b.clickButton(0, 1);
            b.step(1, 1, 0, 0);
            b.clickButton(0, 1);
            b.step(1, 1, -1, 0);
            const ruleBSnap = await renderFrame();
            const ruleBRb = await b.readbackRgba();
            check(ruleBSnap.ruleId === 2 && ruleBSnap.scoreDelta === 17, 'Rule B ruleId/delta');
            check(ruleBSnap.boostClicks === 2, 'Rule B boostClicks=' + ruleBSnap.boostClicks);
            check(ruleBSnap.statusTextUtf8.includes('规则B'), 'HUD missing 规则B: ' + ruleBSnap.statusTextUtf8);
            check(ruleBSnap.webgl2.glError === 0, 'glError after Rule B render');

            swapReport = {
              negativeRcs: {
                badMagic: rBadMagic.rc,
                corruptPayload: rCorrupt.rc,
                badBinding: rBadBind.rc,
                alteredModHash: rAltered.rc,
              },
              ruleAContinuedScore: afterNegStep.score,
              swapMs: swapB.ms,
              ruleBSnap,
              ruleBRb,
            };
          }

          // C10. Repeat the already rendered scene after all timing and readback
          // samples. The budget host's render() explicitly snapshots afterwards,
          // so measure that diagnostic query separately from the Shipping draw.
          const gl = document.getElementById('nova-canvas').getContext('webgl2');
          const proto = WebGL2RenderingContext.prototype;
          const getError = proto.getError;
          const fenceSync = proto.fenceSync;
          let polls = 0;
          let fences = 0;
          let snapshotPolls = 0;
          try {
            proto.getError = function() {
              if (this === gl) ++polls;
              return getError.call(this);
            };
            proto.fenceSync = function(condition, flags) {
              if (this === gl) ++fences;
              return fenceSync.call(this, condition, flags);
            };
            check(b.snapshot().webgl2.glError === 0, 'GL error before warm submission');
            snapshotPolls = polls;
            polls = 0;
            const warm = await renderFrame();
            check(warm.webgl2.glError === 0, 'GL error during warm submission');
          } finally {
            proto.getError = getError;
            proto.fenceSync = fenceSync;
          }
          check(snapshotPolls === 1 && fences > 0, 'missing snapshot or warm submission');
          check(polls === snapshotPolls, 'Shipping warm draw getError count: ' + (polls - snapshotPolls));
          const warmSubmit = { fences, snapshotPolls, drawPolls: polls - snapshotPolls };

          const shut = b.shutdown();
          check(shut.ok === true, 'shutdown leak: ' + JSON.stringify(shut));
          return {
            initSnap, initRb, midSnap, midRb, ctrlEndSnap, ctrlEndRb, restartSnap, restartRb, swapReport, warmSubmit, shutdown: shut,
          };
        })()`);
      },
    });
    const htmlLoadsS1 = requests.slice(reqBeforeS1).filter((u) => u === '/host.html' || u === '/').length;
    assert.equal(htmlLoadsS1, 1, `Expected single page load in Session 1, got ${htmlLoadsS1}`);

    // Pixel assertions on Session 1
    const initVsMid = diffRgbaBase64(s1.output.initRb.rgbaBase64, s1.output.midRb.rgbaBase64);
    assert.ok(initVsMid.diffPixels > 500, `Expected visible pixel change initial->active, got ${initVsMid.diffPixels}`);
    const initVsRestart = diffRgbaBase64(s1.output.initRb.rgbaBase64, s1.output.restartRb.rgbaBase64);
    assert.equal(initVsRestart.diffPixels, 0, `Restart pixel diff must be 0, got ${initVsRestart.diffPixels}`);

    // Verify Chinese HUD boxes contain real rasterized non-background pixels!
    const hudBg = [20, 32, 51]; // #142033
    const rects = s1.output.midSnap.rects;
    const hudNonBg = {
      hudTitle: countNonBgPixelsInRect(s1.output.midRb.rgbaBase64, 640, 384, rects.hudTitle, hudBg),
      hudScore: countNonBgPixelsInRect(s1.output.midRb.rgbaBase64, 640, 384, rects.hudScore, hudBg),
      hudStatus: countNonBgPixelsInRect(s1.output.midRb.rgbaBase64, 640, 384, rects.hudStatus, hudBg),
      boostBtn: countNonBgPixelsInRect(s1.output.midRb.rgbaBase64, 640, 384, rects.boostBtn, hudBg),
      restartBtn: countNonBgPixelsInRect(s1.output.midRb.rgbaBase64, 640, 384, rects.restartBtn, hudBg),
    };
    for (const [k, px] of Object.entries(hudNonBg)) {
      assert.ok(px > 100, `Chinese HUD box ${k} has too few non-bg pixels: ${px}`);
    }

    let swapPixelDiff = null;
    if (tier === 'tier_b') {
      swapPixelDiff = diffRgbaBase64(s1.output.midRb.rgbaBase64, s1.output.swapReport.ruleBRb.rgbaBase64);
      assert.ok(swapPixelDiff.diffPixels > 10000, `Rule B visual frame did not differ from Rule A: ${swapPixelDiff.diffPixels}`);
    }

    if (framesDir) {
      writeFileSync(resolve(framesDir, `${tier}_initial.rgba`), Buffer.from(s1.output.initRb.rgbaBase64, 'base64'));
      writeFileSync(resolve(framesDir, `${tier}_active.rgba`), Buffer.from(s1.output.midRb.rgbaBase64, 'base64'));
      writeFileSync(resolve(framesDir, `${tier}_restarted.rgba`), Buffer.from(s1.output.restartRb.rgbaBase64, 'base64'));
      if (tier === 'tier_b') {
        writeFileSync(resolve(framesDir, `${tier}_rule_b.rgba`), Buffer.from(s1.output.swapReport.ruleBRb.rgbaBase64, 'base64'));
      }
    }

    const midCanonical = extractCanonicalWorld(s1.output.midSnap);
    const controlEndCanonical = extractCanonicalWorld(s1.output.ctrlEndSnap);

    const report = {
      ok: true,
      tier,
      browser: s1.browser,
      warmSubmit: s1.output.warmSubmit,
      pageLoadCountSession1: htmlLoadsS1,
      instantiateMs: s1.bootResult.instantiateMs,
      initialLoadMs: s1.bootResult.initialLoadMs,
      chineseHud: {
        rasterizerBackend: s1.output.midSnap.uiRasterizerBackend,
        glyphsRasterized: s1.output.midSnap.uiGlyphsRasterized,
        domOverflowCount: s1.output.midSnap.domOverflowCount,
        nonBgPixels: hudNonBg,
        titleUtf8: s1.output.midSnap.titleUtf8,
        scoreTextUtf8: s1.output.midSnap.scoreTextUtf8,
        statusTextUtf8: s1.output.midSnap.statusTextUtf8,
      },
      clockAndVfx: {
        simTick: s1.output.midSnap.simTick,
        fixedStepEvents: s1.output.midSnap.fixedStepEvents,
        pulseScale: s1.output.midSnap.pulseScale,
        vfxAliveParticles: s1.output.midSnap.vfxAliveParticles,
        vfxTrailPoints: s1.output.midSnap.vfxTrailPoints,
        vfxFingerprint: s1.output.midSnap.vfxFingerprint,
      },
      gpuReadback: {
        initialSha256: s1.output.initRb.sha256,
        activeSha256: s1.output.midRb.sha256,
        restartedSha256: s1.output.restartRb.sha256,
        initialVsActiveDiffPixels: initVsMid.diffPixels,
        initialVsRestartedDiffPixels: initVsRestart.diffPixels,
        glError: s1.output.ctrlEndSnap.webgl2.glError,
      },
      worldDeterminism: {
        tick12Checksum: midCanonical.stateChecksum,
        tick16Checksum: controlEndCanonical.stateChecksum,
        tick16Score: controlEndCanonical.score,
        tick16PlayerPos: [controlEndCanonical.playerX, controlEndCanonical.playerY],
        tick16ActiveObjects: controlEndCanonical.activeObjects,
      },
      dynamicSwap: tier === 'tier_b' ? {
        negativeRcs: s1.output.swapReport.negativeRcs,
        ruleAContinuedScore: s1.output.swapReport.ruleAContinuedScore,
        swapMs: s1.output.swapReport.swapMs,
        ruleBScore: s1.output.swapReport.ruleBSnap.score,
        ruleBScoreDelta: s1.output.swapReport.ruleBSnap.scoreDelta,
        ruleBLevelId: s1.output.swapReport.ruleBSnap.levelId,
        ruleBStatusUtf8: s1.output.swapReport.ruleBSnap.statusTextUtf8,
        ruleBFrameSha256: s1.output.swapReport.ruleBRb.sha256,
        ruleAVsRuleBDiffPixels: swapPixelDiff.diffPixels,
        compilerEntryCount: s1.output.swapReport.ruleBSnap.script.compilerEntryCount,
        sourceReadCount: s1.output.swapReport.ruleBSnap.script.sourceReadCount,
      } : null,
      shutdownAllClean: true,
    };

    writeFileSync(resolve(reportPath), JSON.stringify(report, null, 2) + '\n', 'utf8');
    console.log(`PASS CHROME_VERIFY tier=${tier} ctrl_tick16_checksum=${controlEndCanonical.stateChecksum} score=${controlEndCanonical.score}`);
  } finally {
    await new Promise((ok) => server.close(ok));
  }
}

main().catch((err) => {
  console.error(err && err.stack ? err.stack : String(err));
  process.exit(1);
});
