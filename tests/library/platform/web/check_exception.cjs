// Managed Web second-frame error and clean restart, using the same diagnostic project as Windows.
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const { parseArgs } = require('node:util');
const { sha, read, write, pinned, openCase, parseEvent, mime } = require('./verify.cjs');

function project(item) {
    const { inputs, target, language, profile, linked } = item.receipt;
    assert.deepEqual([target, language, profile, linked], ['web', 'managed', 'development', true]);
    return pinned(path.join(item.folder, 'src/project/Game.cs'), inputs.project['Game.cs']).toString('utf8');
}

function compare(normal, fault) {
    const game = project(normal);
    const token = '            uint* input = stackalloc uint[InputWords];';
    assert.equal(game.split(token).length, 2);
    const insert = '            if (scope->frameId == 2) throw new InvalidOperationException();';
    assert.equal(project(fault), game.replace(token, insert + (game.includes('\r\n') ? '\r\n' : '\n') + token));
    const inputs = [normal, fault].map(item => {
        const copy = structuredClone(item.receipt.inputs);
        assert.equal(copy.project['Game.cs'], copy.sources['project/Game.cs']);
        delete copy.project['Game.cs'];
        delete copy.sources['project/Game.cs'];
        return copy;
    });
    assert.deepEqual(...inputs);
    assert.notEqual(normal.receipt.buildId, fault.receipt.buildId);
}

function review(item, visit, failure) {
    assert.deepEqual(visit.errors, []);
    assert.equal(visit.pin, item.pin);
    assert(visit.closed && visit.port > 0 && visit.port <= 65535);
    assert.match(visit.renderer, /^ANGLE \(.+(?:D3D11|D3D12|Vulkan)/i);
    assert.doesNotMatch(visit.renderer, /swiftshader|software|basic render|llvmpipe|warp/i);
    for (const [name, hash] of Object.entries(visit.sent)) assert.equal(item.receipt.files[name], hash);
    for (const name of item.required) assert.equal(visit.sent[name], item.receipt.files[name]);
    for (const prefix of ['dotnet.native.', 'NovaBrowser.']) {
        const wasm = [...item.data.keys()].filter(n => n.startsWith('_framework/' + prefix) && n.endsWith('.wasm'));
        assert.equal(wasm.length, 1);
        assert.equal(visit.sent[wasm[0]], item.receipt.files[wasm[0]]);
    }
    const events = visit.log.map(parseEvent).filter(Boolean);
    const all = tag => events.filter(e => e.event === tag);
    function one(tag) {
        const matching = all(tag);
        assert.equal(matching.length, 1, tag);
        return matching[0];
    }
    assert.equal(one('application').appBuildId, item.receipt.buildId);
    const samples = all('sample');
    assert(failure ? samples.length === 1 : samples.length >= 2);
    for (const [index, sample] of samples.entries()) {
        assert.equal(sample.frame, index + 1);
        assert.equal(sample.sdkCalls, sample.frame * 8);
    }
    assert.equal(all('present')[0].frame, 1);
    if (failure) {
        assert.equal(all('present').length, 1);
        assert.equal(one('error').message, 'Error: tick failed 9');
        assert.equal(one('quit').reason, 'error');
        assert.equal(visit.status, '运行失败');
    } else {
        assert.equal(all('error').length, 0);
        assert.equal(visit.status, '已退出');
    }
    const tail = failure ? ['error', 'quit', 'release', 'stopped'] : ['quit', 'release', 'stopped'];
    assert.deepEqual(events.slice(-tail.length).map(e => e.event), tail);
    const release = one('release');
    assert.deepEqual([release.status, release.runtime, release.display, release.state, release.sourceReferences],
                     [0, 0, false, false, 0]);
    const n = samples.length;
    assert.deepEqual([release.frame, release.gameFrames, release.callbacks, release.settled, release.cancelled],
                     [n, n, failure ? n : n - 1, n, failure ? 0 : 1]);
    const stopped = one('stopped');
    assert.deepEqual([stopped.status, stopped.ok, stopped.frame], [0, !failure, n]);
    return { frames: n, released: true, expectedFailure: failure };
}

async function exercise(browser, item, report, failure) {
    const visit = { pin: item.pin, sent: {}, log: [], errors: [] };
    report.visits.push(visit);
    const server = http.createServer((req, res) => {
        const origin = 'http://127.0.0.1:' + visit.port;
        const url = new URL(req.url, origin);
        const name = url.pathname.slice(1);
        const known = req.method === 'GET' && url.origin === origin && 'http://' + req.headers.host === origin;
        const data = known && item.data.get(name);
        if (!data) {
            const ignore = known && name === 'favicon.ico';
            if (!ignore) visit.errors.push('unexpected request: ' + req.url);
            res.writeHead(ignore ? 204 : 404).end();
            return;
        }
        visit.sent[name] = sha(data);
        res.writeHead(200, { 'Content-Type': mime(name), 'Content-Length': data.length, 'Cache-Control': 'no-store' });
        res.end(data);
    });
    await new Promise((resolve, reject) => {
        server.once('error', reject);
        server.listen(0, '127.0.0.1', resolve);
    });
    try {
        visit.port = server.address().port;
        const page = await browser.newPage();
        page.on('pageerror', e => visit.errors.push(String(e)));
        page.on('console', m => visit.log.push(m.text()));
        await page.goto('http://127.0.0.1:' + visit.port + '/index.html');
        if (!failure) {
            await page.waitForFunction(() => globalThis.novaInspect?.()?.frame >= 2);
            await page.locator('#quit').click();
        }
        await page.waitForFunction(() => ['运行失败', '已退出'].includes(document.querySelector('#status').textContent));
        const state = await page.evaluate(async () => {
            const canvas = document.querySelector('#canvas');
            const gl = canvas.getContext('webgl2');
            const info = gl.getExtension('WEBGL_debug_renderer_info');
            await new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)));
            if (!info || !canvas.isConnected || canvas !== document.querySelector('#canvas') ||
                !document.querySelector('#quit').disabled || typeof globalThis.novaInspect === 'function') {
                throw Error('invalid final canvas or incomplete cleanup');
            }
            return { renderer: gl.getParameter(info.UNMASKED_RENDERER_WEBGL),
                     status: document.querySelector('#status').textContent };
        });
        Object.assign(visit, state);
        await page.close();
    } finally {
        await new Promise(resolve => {
            server.close(resolve);
            server.closeAllConnections();
        });
        visit.closed = !server.listening;
    }
}

async function main() {
    const string = { type: 'string' };
    const { values: args } = parseArgs({ options: { package: string, pin: string, fault: string,
        'fault-pin': string, chrome: string, playwright: string, out: string, 'report-pin': string } });
    const healthy = openCase(args.package, args.pin);
    const broken = openCase(args.fault, args['fault-pin']);
    compare(healthy, broken);
    const out = path.resolve(args.out);
    const file = path.join(out, 'report.json');
    let report;
    if (args['report-pin']) {
        report = JSON.parse(pinned(file, args['report-pin']));
    } else {
        for (const item of [healthy, broken]) assert(!out.startsWith(item.folder + path.sep));
        fs.mkdirSync(out);
        const temp = path.join(out, 'temp');
        fs.mkdirSync(temp);
        process.env.TEMP = process.env.TMP = process.env.TMPDIR = temp;
        report = { visits: [], chrome: sha(read(args.chrome)), driver: sha(read(__filename)),
                   verifier: sha(read(require.resolve('./verify.cjs'))) };
        const browser = await require(args.playwright).chromium.launch({
            headless: false, chromiumSandbox: true, executablePath: args.chrome,
            ignoreDefaultArgs: ['--enable-unsafe-swiftshader'],
            args: ['--disable-software-rasterizer', '--disable-background-networking']
        });
        try {
            report.version = browser.version();
            const cdp = await browser.newBrowserCDPSession();
            report.pid = (await cdp.send('SystemInfo.getProcessInfo')).processInfo.find(p => p.type === 'browser').id;
            await exercise(browser, broken, report, true);
            await exercise(browser, healthy, report, false);
        } finally {
            await browser.close();
            report.closed = !browser.isConnected();
            write(file, report);
        }
    }
    assert(report.closed && report.pid > 0 && report.visits.length === 2);
    assert.equal(report.driver, sha(read(__filename)));
    assert.equal(report.verifier, sha(read(require.resolve('./verify.cjs'))));
    openCase(healthy.folder, healthy.pin);
    openCase(broken.folder, broken.pin);
    const failed = review(broken, report.visits[0], true);
    const restored = review(healthy, report.visits[1], false);
    assert.equal(report.visits[0].renderer, report.visits[1].renderer);
    console.log(JSON.stringify({ sha256: sha(read(file)), failed, restored }));
}

main().catch(e => { console.error(e); process.exitCode = 1; });
