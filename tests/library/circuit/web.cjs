// TEST-010-13. Single-package managed Circuit in desktop Chrome on Windows.
// node web.cjs <package-root> <receipt-sha256> <chrome> <playwright-core> <pngjs> <new-output-dir> [--keyboard]
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const http = require('node:http');
const path = require('node:path');
const {setTimeout: delay} = require('node:timers/promises');
const {isDeepStrictEqual} = require('node:util');
const {absolute, mime, parseEvent, pinned, sha, write} = require('../platform/web/verify.cjs');

const startup = ['p/delivery.json', 'p/catalog.json', 'p/startup.pack'];
const controls = {U: [780, 186], D: [780, 338], L: [704, 262], R: [856, 262],
                  undo: [700, 433], reset: [860, 433], advance: [780, 262]};
const keys = {U: 'ArrowUp', D: 'ArrowDown', L: 'ArrowLeft', R: 'ArrowRight',
              undo: 'KeyZ', reset: 'KeyR', advance: 'Enter'};
const wasd = {U: 'KeyW', D: 'KeyS', L: 'KeyA', R: 'KeyD'};
// Cell numbers are row*10 + column. Each route is a fixed sequence of legal
// moves. The expected displacements do not depend on the game implementation.
const levels = [
    {hero: 32, boxes: [34], sockets: [36], moves: 'RRR'},
    {hero: 32, boxes: [23, 43], sockets: [26, 35], moves: 'DRRDRULLLUURRR'},
    {hero: 34, boxes: [23, 25, 44], sockets: [11, 17, 56], moves: 'ULLDLURDDRRRLUURRDDRUU'},
];

function expected(index, moves) {
    const level = levels[index];
    let hero = level.hero;
    const boxes = [...level.boxes];
    for (const move of moves) {
        const offset = {R: 1, L: -1, U: -10, D: 10}[move];
        hero += offset;
        const box = boxes.indexOf(hero);
        if (box !== -1) boxes[box] += offset;
    }
    const tiles = {hero: [hero], lit: [], cell: []};
    for (const box of boxes.sort((a, b) => a - b)) tiles[level.sockets.includes(box) ? 'lit' : 'cell'].push(box);
    const won = !tiles.cell.length;
    const progress = levels.map((_, i) => i < index || (i === index && won) ? 0x46e0b6 :
                                i === index ? 0xffd56b : 0x314866);
    const action = won ? (index === levels.length - 1 ? 'replay' : 'next') : 'up';
    return {tiles, action, progress, steps: String(moves.length).padStart(3, '0')};
}

function counter(data, y) {
    const digits = [63, 6, 91, 79, 102, 109, 125, 7, 127, 111];
    const bars = [[0, -14], [7, -7], [7, 7], [0, 14], [-7, 7], [-7, -7], [0, 0]];
    return [758, 780, 802].map(x => {
        let mask = 0;
        for (const [bit, [dx, dy]] of bars.entries()) {
            const k = 4 * (640 * Math.floor((y + dy) / 1.5) + Math.floor((x + dx) / 1.5));
            if (data.readUIntBE(k, 3) === 0xffffff) mask |= 1 << bit;
        }
        return digits.indexOf(mask);
    }).join('');
}

// Score compositor pixels against opaque texels in the independent PNGs.
// Ignore texel boundaries whose floor could vary with GPU interpolation.
function reference(art, x, y, w, h) {
    const samples = [];
    for (let j = Math.ceil(y / 1.5); j < (y + h) / 1.5 - 1; ++j) {
        for (let i = Math.ceil(x / 1.5); i < (x + w) / 1.5 - 1; ++i) {
            const u = ((i + 0.5) * 1.5 - x) * art.width / w;
            const v = ((j + 0.5) * 1.5 - y) * art.height / h;
            if (Math.abs(u - Math.round(u)) < 0.01 || Math.abs(v - Math.round(v)) < 0.01) continue;
            const k = (Math.floor(v) * art.width + Math.floor(u)) * 4;
            const r = art.data[k], g = art.data[k + 1], b = art.data[k + 2];
            if (art.data[k + 3] === 255 && Math.max(r, g, b) > 90)
                samples.push([(640 * j + i) * 4, r, g, b]);
        }
    }
    assert(samples.length >= 32, 'insufficient opaque samples');
    return pixels => {
        let matches = 0;
        for (const [k, r, g, b] of samples) {
            if (Math.abs(pixels[k] - r) <= 3 && Math.abs(pixels[k + 1] - g) <= 3 &&
                Math.abs(pixels[k + 2] - b) <= 3) ++matches;
        }
        return matches / samples.length;
    };
}

function observer(PNG, report) {
    report.art = {};
    function image(name) {
        const bytes = fs.readFileSync(path.resolve(__dirname, '../../../samples/library/CircuitArt', name + '.png'));
        report.art[name] = sha(bytes);
        return PNG.sync.read(bytes);
    }
    const squares = [];
    for (const type of ['hero', 'cell', 'lit']) {
        const art = image(type);
        for (let y = 1; y <= 5; ++y) for (let x = 1; x <= 7; ++x) {
            squares.push({type, id: 10 * y + x, score: reference(art, 38 + 60 * x, 60 + 60 * y, 60, 60)});
        }
    }
    const buttons = ['next', 'replay'].map(name => ({name, score: reference(image(name), 670, 224, 220, 76)}));
    const up = reference(image('up'), 746, 152, 68, 68);
    return png => {
        const {width, height, data} = PNG.sync.read(png);
        assert.deepEqual([width, height], [640, 360]);
        const tiles = {hero: [], cell: [], lit: []};
        for (const {type, id, score} of squares) if (score(data) >= 0.90) tiles[type].push(id);
        const scores = buttons.map(b => b.score(data));
        const best = Math.max(...scores);
        const action = best >= 0.9 && scores[0] !== scores[1] ? buttons[scores.indexOf(best)].name :
                       up(data) >= 0.9 ? 'up' : null;
        const progress = [690, 780, 870].map(x => data.readUIntBE(4 * (640 * 75 + x / 1.5), 3));
        return {tiles, action, progress, steps: counter(data, action === 'up' ? 262 : 183)};
    };
}

async function exercise({canvas, input, restore, report, dest, PNG}) {
    const observe = observer(PNG, report);
    async function check(label, index, moves) {
        const want = expected(index, moves);
        const deadline = performance.now() + 5000;
        while (true) {
            assert.deepEqual(report.errors, []);
            const png = await canvas.screenshot();
            const actual = observe(png);
            if (isDeepStrictEqual(actual, want) || performance.now() >= deadline) {
                fs.writeFileSync(path.join(dest, label + '.png'), png, {flag: 'wx'});
                report.shots[label] = {actual, sha256: sha(png), eventCount: report.events.length};
                assert.deepEqual(actual, want, label);
                return;
            }
            await delay(80);
        }
    }
    await check('initial', 0, '');
    await input('R');
    await check('move', 0, 'R');
    await input('U'); // A wall blocks this move. The counter must not advance.
    await check('blocked', 0, 'R');
    await input('R');
    await check('push', 0, 'RR');
    await restore();
    await check('restored', 0, 'RR');
    await input('undo');
    await check('undo', 0, 'R');
    await input('reset');
    await check('reset', 0, '');
    for (const [index, {moves}] of levels.entries()) {
        const label = 'level-' + (index + 1);
        let route = '';
        await check(label, index, route);
        for (const move of moves) {
            await input(move, index === 1);
            route += move;
            await check(label + '-' + route.length, index, route);
        }
        console.log(label, moves);
        await input('advance');
    }
    await check('replay', 0, '');
}

// The existing two-release Web matrix requires both q/ and onDemand.pack.
// Circuit must have neither. Inventory actual paths before using receipt values.
function openSingle(folder, pin) {
    const receipt = JSON.parse(pinned(path.join(folder, 'receipt.json'), pin));
    const {schema, target, profile, language, backend, entry, linked, files, inputs, sdkBuildId} = receipt;
    assert.deepEqual([schema, target, profile, language, backend, entry, linked],
        ['nova.platform.app.v1', 'web', 'shipping', 'managed', 'webgl2', 'index.html', true]);
    assert.equal(sha(JSON.stringify(inputs)), receipt.buildId);
    assert.match(sdkBuildId, /^[0-9a-f]{64}$/);
    assert.equal(receipt.languageBuildId, sdkBuildId);
    assert.deepEqual([inputs.target, inputs.profile, inputs.language, inputs.abi, inputs.languageBuildId],
                     [target, profile, language, 3, sdkBuildId]);
    assert.deepEqual(inputs.content, receipt.content);
    assert.deepEqual(Object.keys(receipt.content), ['p']);

    const app = path.join(folder, 'app');
    const data = new Map();
    assert(fs.lstatSync(app).isDirectory());
    for (const file of fs.readdirSync(app, {recursive: true, withFileTypes: true})) {
        const full = path.join(file.parentPath, file.name);
        const name = path.relative(app, full).split(path.sep).join('/');
        assert(!file.isSymbolicLink() && name !== 'q' && !name.startsWith('q/'), name);
        if (!file.isDirectory()) data.set(name, pinned(full, files[name]));
    }
    assert.deepEqual([...data.keys()].sort(), Object.keys(files).sort());
    assert.deepEqual([...data.keys()].filter(x => x.startsWith('p/')).sort(), [...startup].sort());
    for (const name of [entry, 'main.js', 'bootstrap.js', '_framework/dotnet.js', ...startup])
        assert(data.get(name)?.length, 'missing ' + name);
    const pkg = JSON.parse(data.get(startup[0]));
    assert.deepEqual([pkg.schema, pkg.target, pkg.profile, pkg.abi],
                     ['nova.library.delivery.v1', target, profile, inputs.abi]);
    assert(!pkg.sourceMap);
    assert.deepEqual(pkg.packs, {startup: {file: 'startup.pack', size: data.get(startup[2]).length,
                                          sha256: files[startup[2]]}});
    assert.deepEqual(pkg.catalog, {file: 'catalog.json', sha256: files[startup[1]]});
    assert.equal(pkg.contentRevision, pkg.catalog.sha256);
    assert.deepEqual(receipt.content.p, {delivery: files[startup[0]], buildId: pkg.buildId,
                     compatibility: pkg.compatibility, contentRevision: pkg.contentRevision});
    return {receipt, data};
}

function outputFolder(out, folder) {
    assert(path.isAbsolute(out), 'absolute output path required');
    const target = path.join(absolute(path.dirname(out)), path.basename(out));
    for (const parent of [path.resolve(__dirname, '../../..'), folder]) {
        const relative = path.relative(parent, target);
        assert(path.isAbsolute(relative) || relative.split(path.sep)[0] === '..',
               'output must be outside the checkout and package');
    }
    fs.mkdirSync(target);
    return target;
}

async function run() {
    const [, , packageRoot, pin, chrome, playwright, pngjs, out, ...options] = process.argv;
    if (options.length) assert.deepEqual(options, ['--keyboard']);
    const keyboard = options.length !== 0;
    const folder = absolute(packageRoot);
    const {receipt, data} = openSingle(folder, pin);
    const {chromium} = require(absolute(playwright));
    const {PNG} = require(absolute(pngjs));
    const dest = outputFolder(out, folder);
    const temp = path.join(dest, 'temp');
    fs.mkdirSync(temp);
    process.env.TEMP = process.env.TMP = process.env.TMPDIR = temp;
    const report = {pin, buildId: receipt.buildId, keyboard, traffic: [], events: [], shots: {}, errors: []};
    const {events, errors, traffic} = report;
    const server = http.createServer((req, res) => {
        const name = req.url.slice(1).split('?')[0];
        const bytes = data.get(name);
        const status = bytes ? 200 : name === 'favicon.ico' ? 204 : 404;
        traffic.push({name, status});
        if (status === 404) errors.push('unexpected request ' + name);
        res.writeHead(status, {'Content-Type': mime(name)});
        res.end(bytes);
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
        assert.match(report.renderer, /^ANGLE \(.+D3D1[12]/i);
        assert.doesNotMatch(report.renderer, /swiftshader|software|basic render|llvmpipe|warp/i);
        async function restore() {
            const after = events.length;
            await device.evaluate(d => d.loss.loseContext());
            await waitEvent('webglcontextlost', after);
            assert(await device.evaluate(d => d.gl.isContextLost()));
            await page.waitForTimeout(250);
            await device.evaluate(d => d.loss.restoreContext());
            await waitEvent('webglcontextrestored', after);
            assert(await device.evaluate(d => !d.gl.isContextLost() && document.querySelector('#canvas') === d.gl.canvas));
            assert.equal(await device.evaluate(d => d.gl.getParameter(
                d.gl.getExtension('WEBGL_debug_renderer_info').UNMASKED_RENDERER_WEBGL)), report.renderer);
        }
        async function input(action, useWasd = false) {
            const after = events.length;
            if (keyboard) {
                const code = (useWasd ? wasd : keys)[action];
                await page.keyboard.press(code);
                assert.equal((await waitEvent('keydown', after)).code, code);
                assert.equal((await waitEvent('keyup', after)).code, code);
                return;
            }
            const [cx, cy] = controls[action];
            const x = Math.round(cx * 640 / 960), y = Math.round(cy * 360 / 540);
            await canvas.click({position: {x, y}});
            const down = await waitEvent('pointerdown', after);
            const up = await waitEvent('pointerup', after);
            assert.deepEqual([down.x, down.y, down.pointerId], [up.x, up.y, up.pointerId]);
            assert(Math.abs(down.x - x) <= 1 && Math.abs(down.y - y) <= 1);
        }
        await exercise({canvas, input, restore, report, dest, PNG});
        const inputEvents = events.filter(e => /^(pointerdown|pointerup|keydown|keyup)$/.test(e.event));
        const actions = 5 + levels.reduce((sum, level) => sum + level.moves.length + 1, 0);
        assert.equal(inputEvents.length, 2 * actions);
        await page.locator('#quit').click();
        await page.getByText('已退出', {exact: true}).waitFor();
        const stopped = await waitEvent('stopped');
        assert(stopped.ok);
        assert.deepEqual(stopped.requestedPacks, []);
        const names = traffic.map(x => x.name);
        assert.deepEqual(names.filter(x => /^[pq]\//.test(x)), startup);
        const wasm = names.filter(x => x.endsWith('.wasm'));
        for (const name of ['dotnet.native', 'NovaBrowser', 'System.Private.CoreLib'])
            assert(wasm.some(x => x.startsWith('_framework/' + name + '.')), 'missing ' + name);
        assert.deepEqual([...new Set(wasm)].sort(), [...data.keys()].filter(x => x.endsWith('.wasm')).sort());
        assert.deepEqual(errors, []);
        openSingle(folder, pin);
        report.ok = true;
        console.log('PASS Circuit three levels, context recovery, replay and shutdown');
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
