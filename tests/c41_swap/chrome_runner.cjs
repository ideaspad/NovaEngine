'use strict';
// Isolated loopback Headless Chrome WebGL2 runner for tests/c41_swap.
// Serves sealed C41 files read-only from active/shell, B bundles from temp bundle dir,
// and harness HTML/JS from tests/c41_swap. Uses random free HTTP & CDP ports (0) and
// an isolated --user-data-dir.
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const { spawn, spawnSync } = require('node:child_process');
const { performance } = require('node:perf_hooks');
const { setTimeout: delay } = require('node:timers/promises');

const GLOBAL_TIMEOUT_MS = 90000;
const CDP_PORT_TIMEOUT_MS = 20000;
const CDP_TARGET_TIMEOUT_MS = 15000;
const CDP_FETCH_TIMEOUT_MS = 3000;
const WS_OPEN_TIMEOUT_MS = 10000;
const PAGE_LOAD_TIMEOUT_MS = 25000;
const RPC_TIMEOUT_MS = 20000;
const EVALUATE_TIMEOUT_MS = 60000;
const CHROME_EXIT_WAIT_MS = 3000;
const MAX_PATH_LENGTH = 4096;
const MAX_URL_LENGTH = 2048;
const MAX_CONSOLE_ENTRIES = 500;
const MAX_SCREENSHOT_COUNT = 32;
const MAX_SCREENSHOT_BYTES = 16 * 1024 * 1024;
const CONTROL_CHAR_RE = /[\x00-\x1f\x7f]/;
const SAFE_ASSET_RE = /^[A-Za-z0-9._-]+$/;
const SAFE_SCREENSHOT_KEY_RE = /^[A-Za-z0-9_-]{1,64}$/;
const PNG_DATA_URL_RE = /^data:image\/png;base64,((?:[A-Za-z0-9+/]{4})*(?:[A-Za-z0-9+/]{2}==|[A-Za-z0-9+/]{3}=)?)$/;
const ENCODED_TRAVERSAL_RE = /%(?:00|2e|2f|5c)/i;
const PNG_SIGNATURE = Buffer.from([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]);

const SITE_FILES = new Set(['index.html', 'swap_driver.js']);
const SEALED_FILES = new Set(['C41.wasm', 'C41.js', 'A.nvprog', 'A.json', 'lock.json', 'host_bridge.js']);
const BUNDLE_FILES = new Set([
  'B.nvprog',
  'B.json',
  'B_bad_envelope.nvprog',
  'B_bad_magic.nvprog',
  'B_bad_binding.nvprog',
  'B_altered_modhash.nvprog',
]);

const MIME_TYPES = Object.freeze({
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.wasm': 'application/wasm',
  '.nvprog': 'application/octet-stream',
});

function isPlainObject(value) {
  return value !== null && typeof value === 'object' && !Array.isArray(value);
}

function normalizeForCompare(targetPath) {
  const resolved = path.resolve(targetPath);
  return process.platform === 'win32' ? resolved.toLowerCase() : resolved;
}

function isSameOrInside(candidate, root) {
  const rel = path.relative(normalizeForCompare(root), normalizeForCompare(candidate));
  return rel === '' || (!rel.startsWith('..') && !path.isAbsolute(rel));
}

function pathsOverlap(a, b) {
  return isSameOrInside(a, b) || isSameOrInside(b, a);
}

function assertSafeCliPath(raw, label) {
  if (typeof raw !== 'string' || raw.trim().length === 0) {
    throw new Error(`Invalid ${label}: path must be a non-empty string`);
  }
  if (raw.length > MAX_PATH_LENGTH) {
    throw new Error(`Invalid ${label}: path exceeds ${MAX_PATH_LENGTH} characters`);
  }
  if (CONTROL_CHAR_RE.test(raw)) {
    throw new Error(`Invalid ${label}: NUL or control character forbidden`);
  }
  return path.resolve(raw);
}

function assertExistingType(targetPath, label, expectedType) {
  let stat;
  try {
    stat = fs.statSync(targetPath);
  } catch (err) {
    throw new Error(`Missing ${label}: ${targetPath} (${err.code || err.message})`);
  }
  if (expectedType === 'file' && !stat.isFile()) {
    throw new Error(`Invalid ${label}: expected regular file at ${targetPath}`);
  }
  if (expectedType === 'dir' && !stat.isDirectory()) {
    throw new Error(`Invalid ${label}: expected directory at ${targetPath}`);
  }
}

function parseCliArgs(argv) {
  if (!Array.isArray(argv) || argv.length !== 6) {
    throw new Error('Usage: node chrome_runner.cjs <chrome> <siteDir> <sealedShellDir> <bundleDir> <outDir> <profileDir>');
  }
  const chromeExe = assertSafeCliPath(argv[0], 'chrome');
  const siteDir = assertSafeCliPath(argv[1], 'siteDir');
  const sealedShellDir = assertSafeCliPath(argv[2], 'sealedShellDir');
  const bundleDir = assertSafeCliPath(argv[3], 'bundleDir');
  const outDir = assertSafeCliPath(argv[4], 'outDir');
  const profileDir = assertSafeCliPath(argv[5], 'profileDir');

  assertExistingType(chromeExe, 'chrome', 'file');
  assertExistingType(siteDir, 'siteDir', 'dir');
  assertExistingType(sealedShellDir, 'sealedShellDir', 'dir');
  assertExistingType(bundleDir, 'bundleDir', 'dir');

  if (path.parse(outDir).root === outDir) {
    throw new Error(`Invalid outDir: filesystem root forbidden (${outDir})`);
  }
  if (path.parse(profileDir).root === profileDir) {
    throw new Error(`Invalid profileDir: filesystem root forbidden (${profileDir})`);
  }
  if (fs.existsSync(outDir) && !fs.statSync(outDir).isDirectory()) {
    throw new Error(`Invalid outDir: exists and is not a directory (${outDir})`);
  }
  if (fs.existsSync(profileDir) && !fs.statSync(profileDir).isDirectory()) {
    throw new Error(`Invalid profileDir: exists and is not a directory (${profileDir})`);
  }

  for (const [targetLabel, targetPath] of [['outDir', outDir], ['profileDir', profileDir]]) {
    for (const [srcLabel, srcPath] of [
      ['siteDir', siteDir],
      ['sealedShellDir', sealedShellDir],
      ['bundleDir', bundleDir],
    ]) {
      if (pathsOverlap(targetPath, srcPath)) {
        throw new Error(`Unsafe ${targetLabel}: overlaps read-only ${srcLabel} (${targetPath} vs ${srcPath})`);
      }
    }
  }
  if (isSameOrInside(outDir, profileDir)) {
    throw new Error(`Unsafe profileDir: overlaps or contains outDir (${profileDir} vs ${outDir})`);
  }

  return { chromeExe, siteDir, sealedShellDir, bundleDir, outDir, profileDir };
}

function sanitizeLogField(value) {
  const str = typeof value === 'string' ? value : '';
  const cleaned = str.replace(/[\r\n\t\x00-\x1f\x7f]/g, '?').slice(0, 256);
  return cleaned.length > 0 ? cleaned : '(empty)';
}

function resolveContainedRegularFile(rootDir, filename) {
  const rootReal = fs.realpathSync(rootDir);
  const candidate = path.resolve(rootReal, filename);
  if (path.dirname(candidate) !== rootReal) {
    return null;
  }
  if (!fs.existsSync(candidate)) {
    return null;
  }
  const realCandidate = fs.realpathSync(candidate);
  if (!isSameOrInside(realCandidate, rootReal)) {
    return null;
  }
  const stat = fs.statSync(realCandidate);
  if (!stat.isFile()) {
    return null;
  }
  return { filePath: realCandidate, size: stat.size };
}

function resolveHttpRequest(rawUrl, method, hostHeader, expectedPort, dirs) {
  const upperMethod = typeof method === 'string' ? method.toUpperCase() : '';
  const fallbackName = sanitizeLogField(typeof rawUrl === 'string' ? rawUrl : '');
  if (upperMethod !== 'GET' && upperMethod !== 'HEAD') {
    return { status: 405, logName: fallbackName, sourceTag: 'denied', target: null };
  }
  if (hostHeader !== undefined && hostHeader !== null) {
    const normalizedHost = String(hostHeader).toLowerCase();
    const allowedA = `127.0.0.1:${expectedPort}`;
    const allowedB = `localhost:${expectedPort}`;
    if (normalizedHost !== allowedA && normalizedHost !== allowedB) {
      return { status: 403, logName: fallbackName, sourceTag: 'denied', target: null };
    }
  }
  if (
    typeof rawUrl !== 'string' ||
    rawUrl.length === 0 ||
    rawUrl.length > MAX_URL_LENGTH ||
    !rawUrl.startsWith('/') ||
    CONTROL_CHAR_RE.test(rawUrl) ||
    /[\s\\#]/.test(rawUrl) ||
    ENCODED_TRAVERSAL_RE.test(rawUrl)
  ) {
    return { status: 400, logName: fallbackName, sourceTag: 'denied', target: null };
  }

  const cleanUrl = rawUrl.split('?')[0];
  const name = cleanUrl === '/' ? 'index.html' : cleanUrl.slice(1);
  const logName = sanitizeLogField(name);
  if (!SAFE_ASSET_RE.test(name) || name.includes('..') || name.startsWith('.')) {
    return { status: 404, logName, sourceTag: 'denied', target: null };
  }

  let rootDir = null;
  let sourceTag = null;
  if (SITE_FILES.has(name)) {
    rootDir = dirs.siteDir;
    sourceTag = 'site';
  } else if (SEALED_FILES.has(name)) {
    rootDir = dirs.sealedShellDir;
    sourceTag = 'sealed';
  } else if (BUNDLE_FILES.has(name)) {
    rootDir = dirs.bundleDir;
    sourceTag = 'bundle';
  } else {
    return { status: 404, logName, sourceTag: 'denied', target: null };
  }

  const target = resolveContainedRegularFile(rootDir, name);
  if (!target) {
    return { status: 404, logName, sourceTag, target: null };
  }
  return { status: 200, logName, sourceTag, target, method: upperMethod };
}

function validateDebuggerWsUrl(rawUrl, expectedPort) {
  if (typeof rawUrl !== 'string' || rawUrl.length === 0 || CONTROL_CHAR_RE.test(rawUrl)) {
    throw new Error('Invalid CDP webSocketDebuggerUrl');
  }
  let parsed;
  try {
    parsed = new URL(rawUrl);
  } catch (err) {
    throw new Error(`Malformed CDP webSocketDebuggerUrl: ${err.message}`);
  }
  if (
    parsed.protocol !== 'ws:' ||
    parsed.hostname !== '127.0.0.1' ||
    Number(parsed.port) !== expectedPort ||
    !parsed.pathname.startsWith('/devtools/page/')
  ) {
    throw new Error(`Refusing non-loopback or unexpected CDP WebSocket URL: ${rawUrl}`);
  }
  return parsed.toString();
}

function decodeAndSaveScreenshots(screenshots, outDir) {
  if (!isPlainObject(screenshots)) {
    throw new Error('Invalid screenshots payload: expected a plain object');
  }
  const keys = Object.keys(screenshots);
  if (keys.length > MAX_SCREENSHOT_COUNT) {
    throw new Error(`Too many screenshots: ${keys.length} > ${MAX_SCREENSHOT_COUNT}`);
  }
  const savedFiles = [];
  for (const key of keys) {
    if (!SAFE_SCREENSHOT_KEY_RE.test(key)) {
      throw new Error(`Unsafe screenshot key rejected: ${JSON.stringify(key)}`);
    }
    const dataUrl = screenshots[key];
    if (typeof dataUrl !== 'string') {
      throw new Error(`Invalid screenshot dataUrl type for key "${key}"`);
    }
    const match = PNG_DATA_URL_RE.exec(dataUrl);
    if (!match || match[1].length === 0) {
      throw new Error(`Invalid PNG data URL format for screenshot "${key}"`);
    }
    const buf = Buffer.from(match[1], 'base64');
    if (buf.length < PNG_SIGNATURE.length || buf.length > MAX_SCREENSHOT_BYTES) {
      throw new Error(`Screenshot "${key}" decoded size out of bounds: ${buf.length}`);
    }
    if (!buf.subarray(0, PNG_SIGNATURE.length).equals(PNG_SIGNATURE)) {
      throw new Error(`Screenshot "${key}" failed PNG magic header check`);
    }
    const filename = `${key}.png`;
    const dest = path.resolve(outDir, filename);
    if (path.dirname(dest) !== outDir) {
      throw new Error(`Screenshot output path escaped outDir: ${dest}`);
    }
    fs.writeFileSync(dest, buf);
    savedFiles.push(filename);
  }
  return savedFiles;
}

async function terminateProcessTree(child) {
  if (!child || child.exitCode !== null) {
    return;
  }
  const steps = Math.ceil(CHROME_EXIT_WAIT_MS / 50);
  for (let i = 0; i < steps && child.exitCode === null; ++i) {
    await delay(50);
  }
  if (child.exitCode === null) {
    try {
      child.kill('SIGTERM');
    } catch (_) {}
    for (let i = 0; i < 10 && child.exitCode === null; ++i) {
      await delay(50);
    }
  }
  if (child.exitCode === null) {
    try {
      child.kill('SIGKILL');
    } catch (_) {}
  }
  if (child.exitCode === null && process.platform === 'win32' && Number.isInteger(child.pid) && child.pid > 0) {
    try {
      spawnSync('taskkill', ['/PID', String(child.pid), '/T', '/F'], {
        stdio: 'ignore',
        windowsHide: true,
        timeout: 5000,
      });
    } catch (_) {}
  }
}

async function runRunner(argv = process.argv.slice(2)) {
  const config = parseCliArgs(argv);
  const { chromeExe, siteDir, sealedShellDir, bundleDir, outDir, profileDir } = config;

  fs.mkdirSync(outDir, { recursive: true });
  fs.rmSync(profileDir, { recursive: true, force: true });
  fs.mkdirSync(profileDir, { recursive: true });

  const reqLogPath = path.join(outDir, 'requests.txt');
  fs.writeFileSync(reqLogPath, '');

  const output = {
    console: [],
    httpPort: null,
    cdpPort: null,
    profileDir,
  };

  const server = http.createServer((req, res) => {
    const resolved = resolveHttpRequest(
      req.url,
      req.method,
      req.headers ? req.headers.host : undefined,
      output.httpPort,
      { siteDir, sealedShellDir, bundleDir },
    );
    try {
      fs.appendFileSync(reqLogPath, `${resolved.logName}\t${resolved.sourceTag}\n`);
    } catch (_) {}

    if (resolved.status !== 200 || !resolved.target) {
      res.writeHead(resolved.status, {
        'Cache-Control': 'no-store',
        'X-Content-Type-Options': 'nosniff',
      });
      res.end();
      return;
    }

    const ext = path.extname(resolved.target.filePath).toLowerCase();
    res.writeHead(200, {
      'Content-Type': MIME_TYPES[ext] || 'application/octet-stream',
      'Content-Length': String(resolved.target.size),
      'Cache-Control': 'no-store',
      'X-Content-Type-Options': 'nosniff',
      'Cross-Origin-Opener-Policy': 'same-origin',
      'Cross-Origin-Embedder-Policy': 'require-corp',
    });
    if (resolved.method === 'HEAD') {
      res.end();
      return;
    }
    const stream = fs.createReadStream(resolved.target.filePath);
    stream.on('error', () => {
      if (!res.headersSent) {
        res.writeHead(500);
      }
      res.destroy();
    });
    stream.pipe(res);
  });
  server.requestTimeout = 30000;
  server.headersTimeout = 10000;
  server.keepAliveTimeout = 5000;

  let child = null;
  let spawnError = null;
  let ws = null;
  let globalTimer = null;
  let openTimer = null;
  let aborted = false;
  let cleanedUp = false;
  const pendingRpc = new Map();
  let rejectPageLoad = null;

  function failAllPending(reason) {
    const err = reason instanceof Error ? reason : new Error(String(reason));
    for (const [, entry] of pendingRpc.entries()) {
      clearTimeout(entry.timer);
      entry.fail(err);
    }
    pendingRpc.clear();
    if (rejectPageLoad) {
      const fn = rejectPageLoad;
      rejectPageLoad = null;
      fn(err);
    }
  }

  function pushConsoleEntry(entry) {
    if (output.console.length < MAX_CONSOLE_ENTRIES) {
      output.console.push(entry);
    }
  }

  async function runMain() {
    await new Promise((resolve, reject) => {
      const onError = (err) => {
        server.off('listening', onListening);
        reject(err);
      };
      const onListening = () => {
        server.off('error', onError);
        resolve();
      };
      server.once('error', onError);
      server.once('listening', onListening);
      server.listen(0, '127.0.0.1');
    });

    const address = server.address();
    if (!address || typeof address === 'string' || !Number.isInteger(address.port)) {
      throw new Error('Failed to bind local loopback HTTP server');
    }
    output.httpPort = address.port;
    const url = `http://127.0.0.1:${output.httpPort}/`;

    const flags = [
      '--headless=new',
      '--enable-webgl',
      '--ignore-gpu-blocklist',
      '--enable-precise-memory-info',
      '--disable-background-networking',
      '--no-first-run',
      '--no-default-browser-check',
      '--window-size=800,900',
      '--remote-debugging-port=0',
      '--user-data-dir=' + profileDir,
      'about:blank',
    ];
    output.flags = flags;

    const tStart = performance.now();
    const chromeLogFd = fs.openSync(path.join(outDir, 'chrome.log'), 'w');
    try {
      child = spawn(chromeExe, flags, {
        stdio: ['ignore', 'ignore', chromeLogFd],
        windowsHide: true,
      });
    } finally {
      try {
        fs.closeSync(chromeLogFd);
      } catch (_) {}
    }
    child.on('error', (err) => {
      spawnError = err;
    });
    if (!Number.isInteger(child.pid) || child.pid <= 0) {
      throw new Error('Failed to spawn Chrome process');
    }
    fs.writeFileSync(path.join(outDir, 'pid.txt'), String(child.pid));

    const activePortFile = path.join(profileDir, 'DevToolsActivePort');
    const portDeadline = performance.now() + CDP_PORT_TIMEOUT_MS;
    let cdpPort = null;
    while (cdpPort === null) {
      if (aborted) {
        throw new Error('Aborted while waiting for DevToolsActivePort');
      }
      if (spawnError) {
        throw new Error(`Chrome spawn error: ${spawnError.message}`);
      }
      if (child.exitCode !== null) {
        throw new Error(`Chrome exited early with code ${child.exitCode}`);
      }
      if (performance.now() > portDeadline) {
        throw new Error(`Timed out waiting for DevToolsActivePort (${CDP_PORT_TIMEOUT_MS}ms)`);
      }
      await delay(15);
      try {
        const lines = fs.readFileSync(activePortFile, 'utf8').split(/\r?\n/);
        if (lines[1] && /^\d{1,5}$/.test(lines[0])) {
          const parsedPort = Number(lines[0]);
          if (parsedPort >= 1 && parsedPort <= 65535) {
            cdpPort = parsedPort;
          }
        }
      } catch (err) {
        if (!['ENOENT', 'EBUSY', 'EPERM'].includes(err.code)) {
          throw err;
        }
      }
    }
    output.cdpPort = cdpPort;

    const targetDeadline = performance.now() + CDP_TARGET_TIMEOUT_MS;
    let page = null;
    while (!page) {
      if (aborted) {
        throw new Error('Aborted while polling CDP targets');
      }
      if (spawnError) {
        throw new Error(`Chrome spawn error: ${spawnError.message}`);
      }
      if (child.exitCode !== null) {
        throw new Error(`Chrome exited before exposing page target (code ${child.exitCode})`);
      }
      if (performance.now() > targetDeadline) {
        throw new Error(`Timed out waiting for CDP page target (${CDP_TARGET_TIMEOUT_MS}ms)`);
      }
      try {
        const res = await fetch(`http://127.0.0.1:${cdpPort}/json/list`, {
          signal: AbortSignal.timeout(CDP_FETCH_TIMEOUT_MS),
        });
        if (res.ok) {
          const targets = await res.json();
          if (Array.isArray(targets)) {
            page = targets.find((t) => isPlainObject(t) && t.type === 'page' && typeof t.webSocketDebuggerUrl === 'string') || null;
          }
        }
      } catch (_) {
        // Retry until targetDeadline while Chrome finishes bootstrapping its DevTools HTTP endpoint.
      }
      if (!page) {
        await delay(15);
      }
    }

    const wsUrl = validateDebuggerWsUrl(page.webSocketDebuggerUrl, cdpPort);
    ws = new WebSocket(wsUrl);
    await new Promise((resolve, reject) => {
      openTimer = setTimeout(() => {
        openTimer = null;
        reject(new Error(`CDP WebSocket open timed out (${WS_OPEN_TIMEOUT_MS}ms)`));
      }, WS_OPEN_TIMEOUT_MS);
      if (typeof openTimer.unref === 'function') {
        openTimer.unref();
      }
      ws.onopen = () => {
        clearTimeout(openTimer);
        openTimer = null;
        resolve();
      };
      ws.onerror = (ev) => {
        clearTimeout(openTimer);
        openTimer = null;
        reject(new Error(`CDP WebSocket error during connect: ${ev && ev.message ? ev.message : 'connection failed'}`));
      };
    });

    let nextId = 0;
    const send = (method, params = {}, timeoutMs = RPC_TIMEOUT_MS) => new Promise((resolve, reject) => {
      if (aborted || !ws || ws.readyState !== 1) {
        reject(new Error(`CDP WebSocket unavailable for ${method}`));
        return;
      }
      const id = ++nextId;
      const rpcTimer = setTimeout(() => {
        pendingRpc.delete(id);
        reject(new Error(`CDP RPC "${method}" timed out (${timeoutMs}ms)`));
      }, timeoutMs);
      pendingRpc.set(id, { ok: resolve, fail: reject, timer: rpcTimer });
      try {
        ws.send(JSON.stringify({ id, method, params }));
      } catch (err) {
        clearTimeout(rpcTimer);
        pendingRpc.delete(id);
        reject(err);
      }
    });

    let resolvePageLoad = null;
    const pageLoaded = new Promise((resolve, reject) => {
      const loadTimer = setTimeout(() => {
        resolvePageLoad = null;
        rejectPageLoad = null;
        reject(new Error(`Page.loadEventFired timed out (${PAGE_LOAD_TIMEOUT_MS}ms)`));
      }, PAGE_LOAD_TIMEOUT_MS);
      resolvePageLoad = () => {
        clearTimeout(loadTimer);
        resolvePageLoad = null;
        rejectPageLoad = null;
        resolve();
      };
      rejectPageLoad = (err) => {
        clearTimeout(loadTimer);
        resolvePageLoad = null;
        rejectPageLoad = null;
        reject(err);
      };
    });

    ws.onclose = () => {
      failAllPending(new Error('CDP WebSocket closed unexpectedly'));
    };
    ws.onerror = () => {
      failAllPending(new Error('CDP WebSocket transport error'));
    };

    ws.onmessage = async (msg) => {
      if (!msg || typeof msg.data !== 'string') {
        return;
      }
      let payload;
      try {
        payload = JSON.parse(msg.data);
      } catch (err) {
        pushConsoleEntry({ cdpParseError: String(err) });
        return;
      }
      if (!isPlainObject(payload)) {
        return;
      }
      const { id, error, result, method, params } = payload;
      if (typeof id === 'number') {
        const cb = pendingRpc.get(id);
        if (!cb) {
          return;
        }
        pendingRpc.delete(id);
        clearTimeout(cb.timer);
        if (error) {
          cb.fail(new Error(JSON.stringify(error)));
        } else {
          cb.ok(result);
        }
        return;
      }
      if (method === 'Runtime.bindingCalled') {
        if (isPlainObject(params) && params.payload === 'touch') {
          try {
            // #action button is at canvas (240..480, 306..394) -> CSS (120..240, 153..197) -> center (180, 175).
            await send('Input.dispatchTouchEvent', {
              type: 'touchStart',
              touchPoints: [{ x: 180, y: 175, id: 1 }],
            });
            await send('Input.dispatchTouchEvent', {
              type: 'touchEnd',
              touchPoints: [],
            });
          } catch (err) {
            pushConsoleEntry({ touchDispatchError: String(err) });
          }
        }
      } else if (method === 'Page.loadEventFired') {
        if (resolvePageLoad) {
          resolvePageLoad();
        }
      } else if (method === 'Runtime.consoleAPICalled') {
        const args = isPlainObject(params) && Array.isArray(params.args) ? params.args : [];
        pushConsoleEntry(args.map((a) => (isPlainObject(a) ? (a.value ?? a.description) : a)));
      } else if (method === 'Runtime.exceptionThrown') {
        pushConsoleEntry(isPlainObject(params) ? params.exceptionDetails : params);
      }
    };

    output.browser = await send('Browser.getVersion');
    await send('Runtime.enable');
    await send('Page.enable');
    await send('Runtime.addBinding', { name: 'signal' });
    await send('Emulation.setTouchEmulationEnabled', { enabled: true });
    await send('Page.navigate', { url });
    await pageLoaded;

    output.heapBefore = await send('Runtime.getHeapUsage');
    const reply = await send(
      'Runtime.evaluate',
      {
        expression:
          'window.runC41Swap().catch(e => ({ error: String(e), stack: e && e.stack ? String(e.stack) : "", trace: window.__c41SwapTrace || null }))',
        awaitPromise: true,
        returnByValue: true,
      },
      EVALUATE_TIMEOUT_MS,
    );
    output.totalWallMs = Number((performance.now() - tStart).toFixed(3));
    output.heapAfter = await send('Runtime.getHeapUsage');

    if (!isPlainObject(reply)) {
      throw new Error('Runtime.evaluate returned empty reply');
    }
    if (reply.exceptionDetails) {
      throw new Error('Runtime.evaluate exception: ' + JSON.stringify(reply.exceptionDetails));
    }
    const value = isPlainObject(reply.result) ? reply.result.value : null;
    if (!isPlainObject(value)) {
      throw new Error('Runtime.evaluate did not return a trace object');
    }
    if (Object.prototype.hasOwnProperty.call(value, 'screenshots') && value.screenshots !== undefined) {
      value.screenshotFiles = decodeAndSaveScreenshots(value.screenshots, outDir);
      delete value.screenshots;
    }
    output.result = value;
    if (value.error) {
      throw new Error(value.stack || value.error);
    }
  }

  async function cleanup() {
    if (cleanedUp) {
      return;
    }
    cleanedUp = true;
    aborted = true;
    if (globalTimer !== null) {
      clearTimeout(globalTimer);
      globalTimer = null;
    }
    if (openTimer !== null) {
      clearTimeout(openTimer);
      openTimer = null;
    }
    failAllPending(new Error('Chrome runner shutting down'));

    try {
      fs.writeFileSync(path.join(outDir, 'raw.json'), JSON.stringify(output, null, 2) + '\n');
    } catch (_) {}

    if (ws) {
      ws.onmessage = null;
      ws.onclose = null;
      ws.onerror = null;
      if (ws.readyState === 1) {
        try {
          ws.send(JSON.stringify({ id: 999999, method: 'Browser.close' }));
        } catch (_) {}
      }
      try {
        ws.close();
      } catch (_) {}
    }

    try {
      server.closeAllConnections();
      server.close();
    } catch (_) {}

    await terminateProcessTree(child);
  }

  const onSignal = (sig) => {
    output.failure = `Interrupted by ${sig}`;
    process.exitCode = 1;
    cleanup().finally(() => process.exit(1));
  };
  process.once('SIGINT', onSignal);
  process.once('SIGTERM', onSignal);

  const timeout = new Promise((_, reject) => {
    globalTimer = setTimeout(() => {
      aborted = true;
      reject(new Error(`Chrome runner timed out (${GLOBAL_TIMEOUT_MS / 1000}s)`));
    }, GLOBAL_TIMEOUT_MS);
  });

  try {
    await Promise.race([runMain(), timeout]);
  } catch (err) {
    console.error(err, output.console);
    output.failure = String(err);
    process.exitCode = 1;
  } finally {
    process.off('SIGINT', onSignal);
    process.off('SIGTERM', onSignal);
    await cleanup();
  }
  return output;
}

module.exports = {
  assertSafeCliPath,
  decodeAndSaveScreenshots,
  parseCliArgs,
  resolveHttpRequest,
  runRunner,
  sanitizeLogField,
  validateDebuggerWsUrl,
};

if (require.main === module) {
  runRunner().catch((err) => {
    console.error(err && err.stack ? err.stack : String(err));
    process.exit(2);
  });
}
