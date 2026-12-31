// TEST-010-13. Headed Chrome, unmodified Starfall Shipping application.
// node web.cjs <app-root> <receipt-sha256> <chrome> <playwright-core> <pngjs> <new-output-dir>
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const {absolute, mime, openCase, parseEvent, sha, write} = require('../platform/web/verify.cjs');

const root = path.resolve(__dirname, '../../..');
const scale = 640 / 960;
const primary = [480, 366], pause = [902, 45], left = [336, 446], right = [624, 446];
const panel = [192, 78, 576, 224], button = [360, 330, 240, 72];
const states = {
    title: [0x53e5db, 'start'],
    paused: [0xffd16b, 'resume'],
    won: [0x8cfc9f, 'retry'],
    lost: [0xff6688, 'retry'],
};

function outputFolder(out, app) {
    assert(path.isAbsolute(out), 'absolute output path required');
    const target = path.join(absolute(path.dirname(out)), path.basename(out));
    for (const parent of [root, app]) {
        const relative = path.relative(parent, target);
        assert(path.isAbsolute(relative) || relative.split(path.sep)[0] === '..',
               'output must be outside checkout and package');
    }
    fs.mkdirSync(target);
    return target;
}

// Independent visual oracle. Compare the compositor screenshot against source
// pixels, never against a game callback or a previous run's screenshots.
function reference(PNG, name, [x, y, w, h], hashes) {
    const bytes = fs.readFileSync(path.join(root, 'samples/library/StarfallArt/p', name + '.png'));
    hashes[name] = sha(bytes);
    const art = PNG.sync.read(bytes);
    const samples = [];
    for (let j = Math.ceil(y * scale); j < (y + h) * scale - 1; ++j) {
        for (let i = Math.ceil(x * scale); i < (x + w) * scale - 1; ++i) {
            const u = ((i + 0.5) / scale - x) * art.width / w;
            const v = ((j + 0.5) / scale - y) * art.height / h;
            // Texel boundaries are sensitive to the GPU's interpolation precision.
            if (Math.abs(u - Math.round(u)) < 0.01 || Math.abs(v - Math.round(v)) < 0.01) continue;
            const k = (Math.floor(v) * art.width + Math.floor(u)) * 4;
            const r = art.data[k], g = art.data[k + 1], b = art.data[k + 2];
            if (art.data[k + 3] === 255 && Math.max(r, g, b) > 90)
                samples.push([(640 * j + i) * 4, r, g, b]);
        }
    }
    assert(samples.length >= 32, 'insufficient opaque samples for ' + name);
    return pixels => {
        let matches = 0;
        for (const [k, r, g, b] of samples) {
            if (Math.abs(pixels[k] - r) <= 3 && Math.abs(pixels[k + 1] - g) <= 3 &&
                Math.abs(pixels[k + 2] - b) <= 3) ++matches;
        }
        return matches / samples.length;
    };
}

function oracle(PNG, hashes) {
    const refs = {};
    for (const [name, [, action]] of Object.entries(states)) {
        refs[name] = reference(PNG, name, panel, hashes);
        refs[action] ??= reference(PNG, action, button, hashes);
    }
    refs.pause = reference(PNG, 'pause', [876, 19, 52, 52], hashes);
    for (const [lane, [x, y]] of Object.entries({left, right}))
        refs[lane] = reference(PNG, 'ship', [x - 34, y - 36, 68, 72], hashes);
    return (png, state) => {
        const {width, height, data} = PNG.sync.read(png);
        assert.deepEqual([width, height], [640, 360]);
        const menu = states[state];
        const [color, action] = menu || [0x53e5db, 'pause'];
        const k = (width * Math.floor((menu ? 311 : 26) * scale) + 320) * 4;
        const marker = data.readUIntBE(k, 3);
        const imageScore = refs[state](data), buttonScore = refs[action](data);
        return {state, marker, imageScore, buttonScore,
                ok: marker === color && imageScore >= 0.9 && buttonScore >= 0.9};
    };
}

async function run() {
    const [, , folder, pin, chrome, playwright, pngjs, out] = process.argv;
    const item = openCase(folder, pin);
    assert.equal(item.tag, 'ship-managed');
    const {chromium} = require(absolute(playwright));
    const {PNG} = require(absolute(pngjs));
    const dest = outputFolder(out, item.folder);
    const report = {pin, buildId: item.receipt.buildId, art: {}, traffic: [], events: [], shots: {}, errors: []};
    const {events, errors} = report;
    const check = oracle(PNG, report.art);
    const server = http.createServer((req, res) => {
        const name = req.url.slice(1).split('?')[0];
        const data = item.data.get(name);
        const status = data ? 200 : name === 'favicon.ico' ? 204 : 404;
        report.traffic.push({name, status});
        if (status === 404) errors.push('unexpected request ' + name);
        res.writeHead(status, {'Content-Type': mime(name)});
        res.end(data);
    });
    let browser;
    try {
        await new Promise((resolve, reject) => server.once('error', reject).listen(0, '127.0.0.1', resolve));
        browser = await chromium.launch({
            executablePath: absolute(chrome), headless: false, chromiumSandbox: true,
            ignoreDefaultArgs: ['--enable-unsafe-swiftshader'],
            args: ['--disable-software-rasterizer', '--disable-background-networking',
                   '--force-device-scale-factor=1', '--force-color-profile=srgb']
        });
        report.chrome = browser.version();
        const page = await browser.newPage({viewport: {width: 900, height: 600}, deviceScaleFactor: 1});
        page.setDefaultTimeout(15000);
        page.on('crash', () => errors.push('page crashed'));
        page.on('pageerror', e => errors.push(e.message));
        page.on('console', msg => {
            try {
                const row = parseEvent(msg.text());
                if (!row) return;
                events.push(row);
                if (['error', 'inputCapacity', 'contentUnavailable', 'pointercancel'].includes(row.event))
                    errors.push(msg.text());
            } catch (e) { errors.push(e.message); }
        });
        async function waitEvent(event, after = 0) {
            for (let i = 0; i < 300; ++i) {
                assert.deepEqual(errors, []);
                const row = events.slice(after).find(e => e.event === event);
                if (row) return row;
                await page.waitForTimeout(50);
            }
            assert.fail('missing ' + event);
        }
        await page.goto('http://127.0.0.1:' + server.address().port + '/index.html');
        const start = await waitEvent('startup');
        assert.deepEqual([start.width, start.height, start.language, start.profile], [640, 360, 'managed', 'ship']);
        const canvas = page.locator('#canvas');
        const device = await canvas.evaluateHandle(node => {
            const gl = node.getContext('webgl2');
            const debug = gl.getExtension('WEBGL_debug_renderer_info');
            return {gl, loss: gl.getExtension('WEBGL_lose_context'),
                    renderer: gl.getParameter(debug.UNMASKED_RENDERER_WEBGL)};
        });
        report.renderer = await device.evaluate(d => d.renderer);
        console.log(report.chrome, report.renderer, report.buildId);
        assert.match(report.renderer, /^ANGLE \(.+(D3D11|D3D12|Vulkan)/i);
        assert.doesNotMatch(report.renderer, /swiftshader|software|basic render|llvmpipe|warp/i);
        async function observe(label, state, timeout = 5000) {
            const deadline = performance.now() + timeout;
            do {
                assert.deepEqual(errors, []);
                const png = await canvas.screenshot();
                const shot = check(png, state);
                if (shot.ok || performance.now() >= deadline) {
                    fs.writeFileSync(path.join(dest, label + '.png'), png, {flag: 'wx'});
                    report.shots[label] = {...shot, sha256: sha(png), eventCount: events.length};
                    console.log(label, shot);
                    assert(shot.ok, label);
                    return;
                }
                await page.waitForTimeout(100);
            } while (true);
        }
        async function click([cx, cy]) {
            const x = Math.round(cx * scale), y = Math.round(cy * scale);
            const after = events.length;
            await canvas.click({position: {x, y}});
            const down = await waitEvent('pointerdown', after);
            const up = await waitEvent('pointerup', after);
            assert.deepEqual([down.x, down.y, down.pointerId], [up.x, up.y, up.pointerId]);
            assert(Math.abs(down.x - x) <= 1 && Math.abs(down.y - y) <= 1);
            return up.nowMs;
        }
        await observe('title', 'title');
        await click(primary);
        await observe('start', 'left');
        await click(pause);
        await observe('pause', 'paused');
        await page.waitForTimeout(750);
        await observe('frozen', 'paused');
        assert.equal(report.shots.frozen.sha256, report.shots.pause.sha256, 'simulation moved under pause');
        await device.evaluate(d => d.loss.loseContext());
        await waitEvent('webglcontextlost');
        assert(await device.evaluate(d => d.gl.isContextLost()));
        await page.waitForTimeout(250);
        await device.evaluate(d => d.loss.restoreContext());
        await waitEvent('webglcontextrestored');
        assert(await device.evaluate(d => !d.gl.isContextLost() && document.querySelector('#canvas') === d.gl.canvas));
        await observe('restored', 'paused');
        assert.equal(report.shots.restored.sha256, report.shots.pause.sha256, 'paused frame changed on restore');
        // Absolute deadlines from the trusted release avoid accumulating screenshot latency.
        async function steer(label, times) {
            const origin = await click(primary);
            await observe(label, 'left');
            for (const [index, seconds] of times.entries()) {
                const due = origin + seconds * 1000;
                const now = await page.evaluate(() => performance.now());
                if (due > now) await page.waitForTimeout(due - now);
                const at = await click(index % 2 ? left : right);
                assert(Math.abs(at - due) < 1000, 'missed lane change ' + index);
                await observe(label + '-' + index, index % 2 ? 'left' : 'right', 1500);
            }
        }
        // Deliberate hits exhaust the shield and all three lives. Retry on the safe lane.
        await steer('resume', [0.6, 3, 6, 9]);
        await observe('loss', 'lost', 8000);
        await steer('retry', [3, 6, 9, 12, 15, 18, 21]);
        await observe('win', 'won', 12000);
        await click(primary);
        await observe('restart', 'left');
        await page.locator('#quit').click();
        await page.getByText('已退出', {exact: true}).waitFor();
        const stopped = await waitEvent('stopped');
        assert(stopped.ok);
        assert.deepEqual(stopped.requestedPacks, [], 'unused preview prefab fetched');
        assert.deepEqual(report.traffic.filter(x => /^[pq]\//.test(x.name)).map(x => x.name),
                         ['p/delivery.json', 'p/catalog.json', 'p/startup.pack']);
        const wasm = report.traffic.filter(x => x.name.endsWith('.wasm')).map(x => x.name);
        assert(wasm.length > 0);
        assert.deepEqual([...new Set(wasm)].sort(), [...item.data.keys()].filter(x => x.endsWith('.wasm')).sort());
        assert.deepEqual(errors, []);
        openCase(folder, pin);
        report.ok = true;
        console.log('PASS Starfall pause, context restore, loss, retry, victory, restart and exit');
    } catch (e) {
        errors.push(e.stack || String(e));
        throw e;
    } finally {
        server.close();
        if (browser) await browser.close();
        write(path.join(dest, 'report.json'), report);
    }
}

if (require.main === module) run().catch(e => { console.error(e); process.exitCode = 1; });
