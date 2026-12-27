// Headed desktop Chrome against unmodified, pinned LBSHIP application directories.
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');
const { setTimeout: delay } = require('node:timers/promises');
const { args, absolute, mime, read, sha, write, openCase, parseEvent, verifyRun, verify,
        packageStats, startupStats } = require('./verify.cjs');

function serve(item, report) {
    return http.createServer((req, res) => {
        const origin = report.origin;
        const url = new URL(req.url, origin);
        const name = decodeURIComponent(url.pathname.slice(1));
        const known = req.method === 'GET' && origin === 'http://' + req.headers.host && url.origin === origin;
        const data = known && item.data.get(name);
        const status = data ? 200 : known && name === 'favicon.ico' ? 204 : 404;
        const type = mime(name);
        report.visits.at(-1).traffic.push({ source: 'server', url: url.href, method: req.method, status, type,
                                          bytes: data?.length || 0, sha256: data ? sha(data) : null, at: Date.now() });
        if (status === 404) report.errors.push('unexpected request: ' + req.url);
        res.writeHead(status, { 'Content-Type': type, 'Content-Length': data?.length || 0,
                               'Cache-Control': 'public, max-age=3600, immutable' });
        res.end(data || undefined);
    });
}

// Keep references in a Playwright handle, not in new properties or hooks on the page.
function observe() {
    const canvas = document.querySelector('#canvas');
    const gl = canvas.getContext('webgl2');
    const info = gl.getExtension('WEBGL_debug_renderer_info');
    const loss = gl.getExtension('WEBGL_lose_context');
    const inspect = globalThis.novaInspect;
    const dom = [];
    function record(e) {
        dom.push({ type: e.type, trusted: e.isTrusted, target: e.target.id, code: e.code, hidden: document.hidden,
                   x: e.clientX, y: e.clientY, nowMs: performance.now() });
    }
    for (const event of ['keydown', 'keyup', 'pointerdown', 'pointerup', 'click', 'visibilitychange',
                         'webglcontextlost', 'webglcontextrestored']) {
        document.addEventListener(event, record, { capture: true, passive: true });
    }
    const same = () => document.querySelector('#canvas') === canvas && canvas.isConnected && gl.canvas === canvas &&
        !gl.isContextLost() && gl.drawingBufferWidth === canvas.width && gl.drawingBufferHeight === canvas.height;
    const browser = { renderer: info && gl.getParameter(info.UNMASKED_RENDERER_WEBGL),
                      version: gl.getParameter(gl.VERSION), agent: navigator.userAgent,
                      brands: navigator.userAgentData?.brands,
                      href: location.href, timeOrigin: performance.timeOrigin, hasLoss: !!loss };
    function shot() {
        const snapshot = inspect?.();
        const { left, top, width, height } = canvas.getBoundingClientRect();
        return { beforeMs: performance.now(), same: same() && canvas.getContext('webgl2') === gl,
                 error: gl.getError(), visible: !document.hidden && document.hasFocus(),
                 width: canvas.width, height: canvas.height, viewport: { width: innerWidth, height: innerHeight },
                 rect: { left, top, width, height }, snapshot, frozen: Object.isFrozen(snapshot),
                 queryPresent: 'novaInspect' in globalThis };
    }
    async function tail() {
        const raf = [await new Promise(requestAnimationFrame), await new Promise(requestAnimationFrame)];
        return { nowMs: performance.now(), raf, same: same(), queryPresent: 'novaInspect' in globalThis,
                 expired: inspect ? inspect() === null : null, quitDisabled: document.querySelector('#quit').disabled,
                 status: document.querySelector('#status').textContent };
    }
    return { browser, dom, shot, tail, gl, loss };
}

async function exercise(context, report, entry, cache, folder, startupOnly) {
    const out = path.join(folder, cache);
    fs.mkdirSync(out);
    const visit = { cache, url: report.origin + '/' + entry, traffic: [], console: [], marks: [],
                    shots: {}, errors: [], cached: [], memory: [] };
    report.visits.push(visit);
    const page = await context.newPage();
    const cdp = await context.newCDPSession(page);
    const pending = [];
    const events = [];
    const fail = err => visit.errors.push(String(err.stack || err));
    const mark = name => visit.marks.push({ name, at: events.length });
    page.on('pageerror', fail);
    page.on('crash', () => fail('page crashed'));
    page.on('popup', () => fail('unexpected popup'));
    page.on('requestfailed', r => fail('request failed: ' + r.url() + ' ' + r.failure()?.errorText));
    page.on('console', log => {
        const row = { text: log.text(), type: log.type(), source: log.location().url, at: Date.now() };
        visit.console.push(row);
        try {
            const event = parseEvent(row.text);
            if (event) events.push(event);
            if (event?.event === 'error' || row.type === 'error') fail(row.text);
        } catch (error) { fail(error); }
    });
    page.on('response', response => pending.push((async () => {
        const status = response.status();
        const data = status === 204 ? null : await response.body();
        visit.traffic.push({ source: 'browser', url: response.url(), method: response.request().method(),
            type: await response.headerValue('content-type'), bytes: data?.length || 0,
            sha256: data ? sha(data) : null, status, at: Date.now(), timing: response.request().timing() });
    })().catch(fail)));

    let watcher, other;
    async function wait(name, test = () => true) {
        const from = visit.marks.at(-1).at;
        const end = Date.now() + 60000;
        for (;;) {
            if (visit.errors.length) throw Error(visit.errors[0]);
            const found = events.slice(from).find(e => e.event === name && test(e));
            if (found) return found;
            if (Date.now() >= end || page.isClosed()) throw Error('waiting for ' + visit.marks.at(-1).name + '/' + name);
            await delay(5);
        }
    }
    async function draw(outfit) {
        return wait('present', e => e.outfit === outfit && e.desired === outfit);
    }
    async function memory(name) {
        visit.memory.push({ name, at: Date.now(), ...await cdp.send('Runtime.getHeapUsage') });
    }
    async function shot() {
        const name = visit.marks.at(-1).name;
        const before = await watcher.evaluate(o => o.shot());
        const png = await page.screenshot({ path: path.join(out, name + '.png'), scale: 'css', timeout: 15000 });
        const afterMs = await page.evaluate(() => performance.now());
        visit.shots[name] = { ...before, afterMs, sha256: sha(png) };
    }
    async function edge(name, kind, outfit, capture = false) {
        mark(name);
        if (kind === 0) await page.keyboard.down('Space');
        if (kind === 1) await page.keyboard.up('Space');
        if (kind === 2) {
            const r = await page.locator('#canvas').boundingBox();
            // Offset inside the visible square, away from the center chosen for pixel checks.
            await page.mouse.move(Math.floor(r.x + r.width * 0.43), Math.floor(r.y + r.height * 0.61));
            await page.mouse.down();
        }
        if (kind === 3) await page.mouse.up();
        await wait('receipt');
        await draw(outfit);
        if (capture) await shot();
    }
    async function resize(name, width, height, outfit) {
        mark(name);
        await page.setViewportSize({ width, height });
        await wait('resize');
        await draw(outfit);
        await shot();
    }
    try {
        await cdp.send('Network.enable');
        cdp.on('Network.requestServedFromCache', e => visit.cached.push(e));
        cdp.on('Network.responseReceived', ({ requestId, response: r }) => {
            visit.cached.push({ requestId, url: r.url, fromDiskCache: r.fromDiskCache,
                                fromServiceWorker: r.fromServiceWorker });
        });
        await page.setViewportSize({ width: 960, height: 540 });
        await page.bringToFront();
        await memory('blank');
        mark('first');
        await page.goto(visit.url, { waitUntil: 'domcontentloaded', timeout: 60000 });
        await draw(0);
        watcher = await page.evaluateHandle(observe);
        visit.browser = await watcher.evaluate(o => o.browser);
        await shot();
        await edge('keyDown', 0, 1, true);
        await edge('keyUp', 1, 1);
        await memory('changed');
        if (!startupOnly) {
            await resize('small', 512, 352, 1);
            await edge('mouseDown', 2, 0, true);
            await edge('mouseUp', 3, 0);
            await edge('holdKey', 0, 1);
            await edge('holdBoth', 2, 0, true);
            mark('hidden');
            other = await context.newPage();
            await other.bringToFront();
            await wait('visibilitychange', e => e.hidden);
            await wait('state', e => !e.active && !(e.flags & 2));
            await delay(250);
            mark('visible');
            await page.bringToFront();
            await wait('visibilitychange', e => !e.hidden);
            await draw(0);
            await shot();
            mark('staleRelease');
            await page.keyboard.up('Space');
            await page.mouse.up();
            await wait('sample');
            await other.close();
            await resize('large', 960, 540, 0);
            await edge('afterHide', 0, 1, true);
            await edge('releaseKey', 1, 1);
            mark('lost');
            await watcher.evaluate(o => o.loss.loseContext());
            await wait('webglcontextlost');
            await wait('state', e => !e.active && (e.flags & 4));
            await delay(250);
            mark('restored');
            await watcher.evaluate(o => o.loss.restoreContext());
            await wait('webglcontextrestored');
            await draw(1);
            await shot();
            await memory('restored');
            await edge('afterLoss', 2, 0, true);
            await edge('releaseMouse', 3, 0);
            await wait('sample', e => !e.readback && e.frame >= 120);
        }
        mark('quit');
        await page.locator('#quit').click({ timeout: 15000 });
        await wait('stopped');
        visit.surface = await Promise.race([
            watcher.evaluate(o => o.tail()),
            delay(15000, null, { ref: false }).then(() => { throw Error('post-exit RAF timeout'); }),
        ]);
        visit.dom = await watcher.evaluate(o => o.dom);
        visit.timing = await page.evaluate(() => ({
            navigation: performance.getEntriesByType('navigation').map(e => e.toJSON()),
            resources: performance.getEntriesByType('resource').map(e => e.toJSON()),
        }));
        await memory('stopped');
    } finally {
        await Promise.all(pending);
        if (watcher && !visit.dom) visit.dom = await watcher.evaluate(o => o.dom).catch(fail);
        if (other && !other.isClosed()) await other.close().catch(fail);
        await page.close().catch(fail);
    }
}

// The pipe used by launch() can be ready before Chrome publishes its separate TCP endpoint.
// Accept the port only after the full two-line record is present, never a numeric prefix.
function publishedPort(content) {
    const lines = content.replaceAll('\r\n', '\n').split('\n');
    if (lines.length === 1 && (content === '' || /^[1-9]\d{0,4}\r?$/.test(content) &&
        Number(content) <= 65535)) return null;
    const port = Number(lines[0]);
    assert(/^[1-9]\d{0,4}$/.test(lines[0]) && port <= 65535 && lines.length > 1, 'invalid debug port');
    assert(lines.length === 2 || lines.length === 3 && lines[2] === '', 'extra debug port lines');
    const endpoint = lines[1].replace(/\r$/, '');
    const template = '/devtools/browser/xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx';
    assert(endpoint.length <= template.length, 'invalid browser endpoint');
    for (let i = 0; i < endpoint.length; ++i) {
        assert(template[i] === 'x' ? /[0-9a-f]/i.test(endpoint[i]) : endpoint[i] === template[i],
               'invalid browser endpoint');
    }
    if (endpoint.length === template.length) return port;
    assert(lines.length === 2 && !lines[1].endsWith('\r'), 'incomplete browser endpoint line');
    return null;
}

async function waitForPort(readCurrent, connected, stats, timeoutMs = 15000) {
    const start = performance.now();
    Object.assign(stats, { timeoutMs, attempts: 0, missing: 0, incomplete: 0 });
    try {
        for (;;) {
            assert(connected(), 'Chrome disconnected before publishing its port');
            assert(performance.now() - start < timeoutMs, 'timed out waiting for DevToolsActivePort');
            ++stats.attempts;
            let bytes;
            try {
                bytes = readCurrent();
            } catch (error) {
                if (error.code !== 'ENOENT') throw error;
                ++stats.missing;
            }
            if (bytes !== undefined) {
                const port = publishedPort(bytes.toString('utf8'));
                if (port !== null) return port;
                ++stats.incomplete;
            }
            await delay(25);
        }
    } finally {
        stats.elapsedMs = performance.now() - start;
    }
}

module.exports = { publishedPort, waitForPort };

async function launch(options, item, run, out) {
    const report = { receipt: item.pin, tag: item.tag, visits: [], errors: [], lifecycle: [] };
    const server = serve(item, report);
    const fail = error => report.errors.push(String(error.stack || error));
    let browser, client, context;
    try {
        await new Promise((resolve, reject) => {
            server.once('error', reject);
            server.listen(0, '127.0.0.1', resolve);
        });
        report.origin = 'http://127.0.0.1:' + server.address().port;
        report.lifecycle.push('listening');
        const temp = path.join(out, 'temp');
        fs.mkdirSync(temp);
        process.env.TEMP = process.env.TMP = process.env.TMPDIR = temp;
        browser = await require(options.playwright).chromium.launch({
            executablePath: options.chrome, headless: false, chromiumSandbox: true, timeout: 60000,
            ignoreDefaultArgs: ['--enable-unsafe-swiftshader'],
            args: ['--enable-automation', '--window-size=1050,700', '--disable-software-rasterizer',
                   '--force-device-scale-factor=1', '--remote-debugging-address=127.0.0.1',
                   '--remote-debugging-port=0', '--disable-background-networking'],
        });
        report.lifecycle.push('launched');
        browser.once('disconnected', () => report.lifecycle.push('disconnected'));
        report.version = browser.version();
        const cdp = await browser.newBrowserCDPSession();
        report.product = (await cdp.send('Browser.getVersion')).product;
        report.flags = (await cdp.send('Browser.getBrowserCommandLine')).arguments;
        report.profile = report.flags.find(x => x.startsWith('--user-data-dir=')).slice('--user-data-dir='.length);
        report.pid = (await cdp.send('SystemInfo.getProcessInfo')).processInfo.find(p => p.type === 'browser').id;
        report.gpu = (await cdp.send('SystemInfo.getInfo')).gpu.devices;
        // Playwright forces focus in new contexts, suppressing real visibilitychange.
        // Use only this launch's fresh profile and default context, with overrides disabled.
        assert.equal(path.dirname(report.profile), temp, 'temporary profile outside run directory');
        const file = path.join(report.profile, 'DevToolsActivePort');
        report.portWait = {};
        const port = await waitForPort(() => read(file), () => browser.isConnected(), report.portWait);
        report.debugPort = port;
        client = await require(options.playwright).chromium.connectOverCDP('http://127.0.0.1:' + port,
            { noDefaults: true, isLocal: true, timeout: 15000 });
        [context] = client.contexts();
        assert.equal(client.contexts().length, 1);
        const attached = await client.newBrowserCDPSession();
        const info = await attached.send('SystemInfo.getProcessInfo');
        assert.equal(info.processInfo.find(p => p.type === 'browser').id, report.pid);
        context.once('close', () => report.lifecycle.push('context-closed'));
        await context.newPage(); // Keep the window alive between independent visits.
        for (const cache of ['first', 'repeat']) {
            await exercise(context, report, item.receipt.entry, cache, out, options['startup-only']);
        }
    } catch (error) {
        fail(error);
    } finally {
        if (client) await client.close().catch(fail);
        if (browser) await browser.close().catch(fail);
        if (server.listening) {
            await new Promise(resolve => {
                server.close(resolve);
                server.closeAllConnections();
            });
            report.lifecycle.push('server-closed');
        }
        report.listening = server.listening;
        report.connected = browser?.isConnected();
        report.profileRetained = !!report.profile && fs.existsSync(report.profile);
        const file = path.join(out, 'raw.json');
        write(file, report);
        run.sha256 = sha(read(file));
    }
    if (report.errors.length) throw Error(report.errors[0]);
    run.stats = verifyRun(item, out, report, options.PNG, options['startup-only']);
}

function identity(options) {
    const { chrome, playwright, pngjs } = options;
    const files = [chrome, process.execPath, __filename, require.resolve('./verify.cjs'),
                   path.join(playwright, 'package.json'), path.join(pngjs, 'package.json')];
    return Object.fromEntries(files.map(file => [file, sha(read(file))]));
}

async function main() {
    const options = args(true);
    const { output, cases } = options;
    options.playwright = absolute(options.playwright);
    options.chrome = absolute(options.chrome);
    const repeat = Number(options.repeat ?? '1');
    assert(Number.isSafeInteger(repeat) && repeat >= 1, 'positive --repeat required');
    const parent = absolute(path.dirname(output));
    const repo = path.resolve(__dirname, '../../../..');
    for (const root of [repo, ...cases.map(item => item.folder)]) {
        const relative = path.relative(root, parent);
        assert(path.isAbsolute(relative) || relative === '..' || relative.startsWith('..' + path.sep),
               'output must be outside the repo and installed cases');
    }
    fs.mkdirSync(output);
    const summary = {
        repeat, startupOnly: !!options['startup-only'], variantHalf: !!options['variant-half'],
        tools: identity(options), node: process.version,
        playwright: require(path.join(options.playwright, 'package.json')).version, argv: process.argv,
        os: os.version(), cpu: os.cpus()[0]?.model, memory: os.totalmem(), start: new Date().toISOString(),
        runs: [], errors: [], packages: {},
    };
    for (const item of cases) {
        for (let index = 1; index <= repeat; ++index) {
            const name = item.tag + '-' + index;
            const run = { name, tag: item.tag };
            summary.runs.push(run);
            const out = path.join(output, name);
            fs.mkdirSync(out);
            try {
                await launch(options, item, run, out);
                console.log('%s: %d visits checked (%s)', name, run.stats.length, run.sha256);
            } catch (error) {
                summary.errors.push({ name, notRun: repeat - index, error: String(error.stack || error) });
                console.error('%s: %s', name, error.message);
                break;
            }
        }
    }
    try {
        for (const item of cases) {
            openCase(item.folder, item.pin);
            const first = summary.runs.filter(r => r.tag === item.tag && r.stats).map(r => r.stats[0]);
            if (first.length) summary.packages[item.tag] = packageStats(item, first);
        }
        assert.deepEqual(identity(options), summary.tools, 'driver or browser changed during run');
    } catch (error) {
        summary.errors.push({ error: String(error.stack || error) });
    }
    if (!summary.errors.length) summary.startup = startupStats(summary.runs);
    summary.end = new Date().toISOString();
    const file = path.join(output, 'summary.json');
    write(file, summary);
    const pin = sha(read(file));
    console.log('summary.json sha256 %s', pin);
    if (summary.errors.length) process.exitCode = 1;
    else verify(options, pin);
}

if (require.main === module) main().catch(error => { console.error(error); process.exitCode = 1; });
