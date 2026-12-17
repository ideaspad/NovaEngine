'use strict';
// Isolated loopback Headless Chrome WebGL2 runner for tests/c41_swap.
// Serves sealed C41 files read-only from active/shell, B bundles from temp bundle dir,
// and harness HTML/JS from tests/c41_swap. Uses random free HTTP & CDP ports (0) and
// an isolated --user-data-dir.
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const { spawn } = require('node:child_process');
const { setTimeout: delay } = require('node:timers/promises');

const [chromeExe, siteDir, sealedShellDir, bundleDir, outDir, profileDir] = process.argv.slice(2);
if (!chromeExe || !siteDir || !sealedShellDir || !bundleDir || !outDir || !profileDir) {
  console.error('Usage: node chrome_runner.cjs <chrome> <siteDir> <sealedShellDir> <bundleDir> <outDir> <profileDir>');
  process.exit(2);
}

fs.mkdirSync(outDir, { recursive: true });
fs.rmSync(profileDir, { recursive: true, force: true });
fs.mkdirSync(profileDir, { recursive: true });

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

const MIME_TYPES = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'application/javascript; charset=utf-8',
  '.json': 'application/json; charset=utf-8',
  '.wasm': 'application/wasm',
  '.nvprog': 'application/octet-stream',
};

const reqLogPath = path.join(outDir, 'requests.txt');
fs.writeFileSync(reqLogPath, '');

const server = http.createServer((req, res) => {
  const cleanUrl = (req.url || '/').split('?')[0];
  const name = cleanUrl === '/' ? 'index.html' : cleanUrl.slice(1);
  let targetPath = null;
  let sourceTag = null;
  if (SITE_FILES.has(name)) {
    targetPath = path.join(siteDir, name);
    sourceTag = 'site';
  } else if (SEALED_FILES.has(name)) {
    targetPath = path.join(sealedShellDir, name);
    sourceTag = 'sealed';
  } else if (BUNDLE_FILES.has(name)) {
    targetPath = path.join(bundleDir, name);
    sourceTag = 'bundle';
  }

  fs.appendFileSync(reqLogPath, `${name}\t${sourceTag || 'denied'}\n`);
  if (!targetPath || !fs.existsSync(targetPath)) {
    res.writeHead(404);
    res.end();
    return;
  }

  const ext = path.extname(targetPath);
  res.writeHead(200, {
    'Content-Type': MIME_TYPES[ext] || 'application/octet-stream',
    'Cache-Control': 'no-store',
    'Cross-Origin-Opener-Policy': 'same-origin',
    'Cross-Origin-Embedder-Policy': 'require-corp',
  });
  fs.createReadStream(targetPath).pipe(res);
});

let child = null;
let ws = null;
let timer = null;
let send = null;
const output = {
  console: [],
  httpPort: null,
  cdpPort: null,
  profileDir,
};

async function main() {
  await new Promise((resolve) => server.listen(0, '127.0.0.1', resolve));
  output.httpPort = server.address().port;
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
  child = spawn(chromeExe, flags, {
    stdio: ['ignore', 'ignore', chromeLogFd],
    windowsHide: true,
  });
  fs.writeFileSync(path.join(outDir, 'pid.txt'), String(child.pid));

  const activePortFile = path.join(profileDir, 'DevToolsActivePort');
  let cdpPort = null;
  while (!cdpPort) {
    if (child.exitCode !== null) {
      throw new Error('Chrome exited early with code ' + child.exitCode);
    }
    await delay(15);
    try {
      const lines = fs.readFileSync(activePortFile, 'utf8').split(/\r?\n/);
      if (lines[1] && /^\d+$/.test(lines[0])) {
        cdpPort = lines[0];
      }
    } catch (err) {
      if (!['ENOENT', 'EBUSY', 'EPERM'].includes(err.code)) {
        throw err;
      }
    }
  }
  output.cdpPort = Number(cdpPort);

  let page = null;
  while (!page) {
    const targets = await (await fetch(`http://127.0.0.1:${cdpPort}/json/list`)).json();
    page = targets.find((t) => t.type === 'page');
    if (!page) {
      await delay(15);
    }
  }

  ws = new WebSocket(page.webSocketDebuggerUrl);
  await new Promise((ok, fail) => {
    ws.onopen = ok;
    ws.onerror = fail;
  });

  let nextId = 0;
  const pendingRpc = new Map();
  send = (method, params = {}) => new Promise((ok, fail) => {
    const id = ++nextId;
    pendingRpc.set(id, { ok, fail });
    ws.send(JSON.stringify({ id, method, params }));
  });

  let onPageLoad = null;
  const pageLoaded = new Promise((resolve) => {
    onPageLoad = resolve;
  });

  ws.onmessage = async (msg) => {
    const { id, error, result, method, params } = JSON.parse(msg.data);
    if (id) {
      const cb = pendingRpc.get(id);
      pendingRpc.delete(id);
      if (error) {
        cb.fail(new Error(JSON.stringify(error)));
      } else {
        cb.ok(result);
      }
      return;
    }
    if (method === 'Runtime.bindingCalled') {
      if (params.payload === 'touch') {
        // #action button is at canvas (240..480, 306..394) -> CSS (120..240, 153..197) -> center (180, 175).
        await send('Input.dispatchTouchEvent', {
          type: 'touchStart',
          touchPoints: [{ x: 180, y: 175, id: 1 }],
        });
        await send('Input.dispatchTouchEvent', {
          type: 'touchEnd',
          touchPoints: [],
        });
      }
    } else if (method === 'Page.loadEventFired') {
      if (onPageLoad) {
        onPageLoad();
      }
    } else if (method === 'Runtime.consoleAPICalled') {
      output.console.push(params.args.map((a) => a.value ?? a.description));
    } else if (method === 'Runtime.exceptionThrown') {
      output.console.push(params.exceptionDetails);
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
  const reply = await send('Runtime.evaluate', {
    expression: 'window.runC41Swap().catch(e => ({ error: String(e), stack: e.stack, trace }))',
    awaitPromise: true,
    returnByValue: true,
  });
  output.totalWallMs = Number((performance.now() - tStart).toFixed(3));
  output.heapAfter = await send('Runtime.getHeapUsage');

  if (reply.exceptionDetails) {
    throw new Error('Runtime.evaluate exception: ' + JSON.stringify(reply.exceptionDetails));
  }
  const value = reply.result.value;
  if (value && value.screenshots) {
    for (const [key, dataUrl] of Object.entries(value.screenshots)) {
      const b64 = dataUrl.split(',')[1];
      fs.writeFileSync(path.join(outDir, key + '.png'), Buffer.from(b64, 'base64'));
    }
    value.screenshotFiles = Object.keys(value.screenshots).map((k) => k + '.png');
    delete value.screenshots;
  }
  output.result = value;
  if (value && value.error) {
    throw new Error(value.stack || value.error);
  }
}

const timeout = new Promise((_, reject) => {
  timer = setTimeout(() => reject(new Error('Chrome runner timed out (90s)')), 90000);
});

Promise.race([main(), timeout]).catch((err) => {
  console.error(err, output.console);
  output.failure = String(err);
  process.exitCode = 1;
}).finally(async () => {
  clearTimeout(timer);
  fs.writeFileSync(path.join(outDir, 'raw.json'), JSON.stringify(output, null, 2));
  if (ws && ws.readyState === 1 && send) {
    try {
      ws.send(JSON.stringify({ id: 999999, method: 'Browser.close' }));
    } catch (_) {}
    ws.onmessage = null;
    ws.close();
  }
  server.closeAllConnections();
  server.close();
  if (child && child.exitCode === null) {
    for (let i = 0; i < 60 && child.exitCode === null; ++i) {
      await delay(50);
    }
    if (child.exitCode === null) {
      child.kill();
    }
  }
});
