// Small invented records for negative tests only. These are not browser or performance evidence.
'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { parseArgs } = require('node:util');
const { absolute, write, sha, openCase, mime, network, scenario, distribution, packageStats,
        verifyRun, startupStats, halfOpacity } = require('./verify.cjs');
const { values } = parseArgs({ options: { pngjs: { type: 'string' }, output: { type: 'string' } } });
const { PNG } = require(absolute(values.pngjs));
const out = values.output;
assert(path.isAbsolute(out));
fs.mkdirSync(out);
const app = path.join(out, 'app');
fs.mkdirSync(app);

function fixture() {
    const files = {};
    function add(name, bytes) {
        fs.writeFileSync(path.join(app, name), bytes, { flag: 'wx' });
        files[name] = sha(bytes);
    }
    for (const name of ['index.html', 'main.js', 'bootstrap.js', 'nova.js', 'nova.wasm']) add(name, 'test ' + name);
    for (const name of ['p', 'q']) {
        fs.mkdirSync(path.join(app, name));
        const packs = {};
        for (const key of ['startup', 'onDemand']) {
            const data = Buffer.from(name + key);
            add(name + '/' + key + '.pack', data);
            packs[key] = { file: key + '.pack', size: data.length, sha256: sha(data) };
        }
        add(name + '/catalog.json', name);
        add(name + '/delivery.json', JSON.stringify({
            target: 'web', profile: 'development', buildId: sha('package'), compatibility: sha('abi'), abi: 1,
            contentRevision: sha(name), packs, catalog: { file: 'catalog.json', sha256: sha(name) },
        }));
    }
    const file = path.join(out, 'receipt.json');
    const content = Object.fromEntries(['p', 'q'].map(name => [name, {
        delivery: files[name + '/delivery.json'], buildId: sha('package'),
        compatibility: sha('abi'), contentRevision: sha(name),
    }]));
    const inputs = { target: 'web', profile: 'development', language: 'native', languageBuildId: sha('sdk'),
                     project: {}, sources: {}, content, abi: 1 };
    write(file, { ...inputs, inputs, files, entry: 'index.html', schema: 'nova.platform.app.v1',
                  backend: 'webgl2', linked: true, buildId: sha(JSON.stringify(inputs)), sdkBuildId: sha('sdk') });
    return sha(fs.readFileSync(file));
}

const pin = fixture();
const item = openCase(out, pin);
const origin = 'http://127.0.0.1:31337';
const traffic = [];
for (const [name, data] of item.data) {
    for (const source of ['server', 'browser']) {
        traffic.push({ source, method: 'GET', url: origin + '/' + name, type: mime(name),
                       bytes: data.length, sha256: sha(data), status: 200 });
    }
}
const page = { cache: 'first', url: origin + '/index.html', traffic };
const download = network(item, page, origin);
assert.equal(download.browserFiles, item.data.size);
const pkg = packageStats(item, [download]);
assert.equal(pkg.wasmBytes, item.data.get('nova.wasm').length);
assert.equal(pkg.brotliBytes, pkg.files['nova.wasm'].brotli.bytes);
assert.equal(pkg.deployedBytes, download.responseBodyBytes);

function synthetic() {
    const events = [], marks = [], dom = [], shots = {};
    let frame = 0, generation = 1, mount = 1, device = 1, targetGeneration = 1;
    let width = 640, height = 360, nowMs = 0, serial = 0, outfit = 0, pressed = 0, captured = 0;
    const mark = name => marks.push({ name, at: events.length });
    const emit = (event, fields) => events.push({ event, frame, nowMs: ++nowMs, ...fields });
    const trusted = (type, fields) => dom.push({ type, trusted: true, ...fields });
    function state(flags) {
        const active = flags === 11;
        emit('state', { flags, generation, active, focused: active, suspended: !active, pressed, captured });
    }
    function draw(ack = false, readback = true) {
        ++frame;
        const data = { batchFrequency: 1000, batchTicks: frame, sdkCalls: frame * 8, batched: frame * 3,
                       callbackFrequency: 1000, emptyTicks: 0, singleTicks: frame, callbackTicks: frame - 1,
                       copiedBytes: frame * 24, managedBytes: 0, gc0: 0, gc1: 0, gc2: 0 };
        emit('sample', { ...data, elapsedNs: 0, cpuMs: 1, readback });
        if (!readback) return;
        if (ack) emit('receipt', { serial, deliveredFrame: frame, result: 2 });
        emit('present', { ...data, version: outfit, outfit, desired: outfit, width, height, mount, generation,
            device, targetGeneration, submission: frame, token: frame, present: frame, elapsedNs: 0, nowNs: frame,
            phase: 5, changeStatus: 0, changeFault: 0, effective: frame, changeSerial: mount,
            managed: false, alpha: 255, r: outfit ? 0 : 255, g: outfit ? 255 : 0, b: 0, a: 255, pressed, captured,
            edges: ack ? 1 : 0, callbacks: frame - 1, settled: frame - 1, texturePeak: 1, stagingPeak: 1,
            assetPeak: 1, uploads: 1, build: sha('package'), revision: sha(outfit ? 'q' : 'p') });
    }
    function shot() {
        const name = marks.at(-1).name;
        const image = new PNG({ width, height });
        image.data.fill(Buffer.from([0, 0, 0, 255]));
        const color = Buffer.from(outfit ? [0, 255, 0, 255] : [255, 0, 0, 255]);
        for (let y = height / 4; y < 3 * height / 4; ++y) {
            const offset = 4 * (y * width + width / 2);
            image.data.fill(color, offset - height, offset + height);
        }
        const data = PNG.sync.write(image);
        fs.writeFileSync(path.join(out, name + '.png'), data, { flag: 'wx' });
        shots[name] = { width, height, viewport: { width, height }, rect: { left: 0, top: 0, width, height },
            same: true, error: 0, visible: true, frozen: true, queryPresent: true, beforeMs: nowMs, afterMs: nowMs,
            sha256: sha(data), snapshot: { runtime: 1, generation: 1, device, targetGeneration, frame, active: true,
                                         width, height, outfit, desired: outfit } };
    }
    function edge(name, kind, picture = false) {
        mark(name);
        const type = ['keydown', 'keyup', 'pointerdown', 'pointerup'][kind];
        const code = kind < 2 ? 0 : 1;
        const x = code * 20, y = code * 40;
        trusted(type, { target: 'canvas', code: 'Space', x, y });
        emit(type, code ? { x, y, pointerType: 'mouse', clientX: x, clientY: y, width, height, left: 0,
                            top: 0, cssWidth: width, cssHeight: height } : { code: 'Space' });
        emit('input', { serial: ++serial, kind, code, generation, x, y, hasPosition: kind >= 2 });
        if (code === 0) pressed = kind === 0 ? 1 : 0;
        else captured = kind === 2 ? 2 : 0;
        if (!(kind & 1)) { outfit ^= 1; ++mount; }
        draw(true);
        if (picture) shot();
    }
    function resize(name, w, h) {
        mark(name);
        width = w; height = h;
        ++targetGeneration;
        emit('resize', { width, height });
        draw();
        shot();
    }
    mark('first');
    emit('application', { runtime: 1, generation: 1, appBuildId: item.receipt.buildId, abi: 1, status: 0 });
    emit('startup', { language: 'native', profile: 'dev', width, height, dpr: 1 });
    state(11);
    draw();
    shot();
    edge('keyDown', 0, true);
    edge('keyUp', 1);
    resize('small', 512, 288);
    edge('mouseDown', 2, true);
    edge('mouseUp', 3);
    edge('holdKey', 0);
    edge('holdBoth', 2, true);
    mark('hidden');
    emit('blur');
    trusted('visibilitychange', { hidden: true });
    emit('visibilitychange', { hidden: true });
    pressed = captured = 0;
    ++generation;
    state(8);
    mark('visible');
    trusted('visibilitychange', { hidden: false });
    emit('visibilitychange', { hidden: false });
    emit('focus');
    state(11);
    draw();
    shot();
    mark('staleRelease');
    resize('large', 640, 360);
    edge('afterHide', 0, true);
    edge('releaseKey', 1);
    mark('lost');
    trusted('webglcontextlost');
    emit('webglcontextlost');
    ++generation;
    state(15);
    mark('restored');
    trusted('webglcontextrestored');
    emit('webglcontextrestored');
    ++device;
    state(11);
    draw();
    shot();
    edge('afterLoss', 2, true);
    edge('releaseMouse', 3);
    while (frame < 120) draw(false, false);
    mark('quit');
    trusted('click', { target: 'quit' });
    emit('quit', { reason: 'button' });
    emit('release', { status: 0, runtime: 0, display: false, state: false, sourceReferences: 0, gameFrames: frame,
                      callbacks: frame - 1, settled: frame, cancelled: 1 });
    emit('stopped', { ok: true, status: 0 });
    return { errors: [], events, marks, shots, dom, surface: { same: true, status: '已退出', quitDisabled: true,
             raf: [1, 2], nowMs, queryPresent: false, expired: true } };
}

function check(data, startupOnly = false) {
    const logs = data.events.map(row => ({ type: 'info', text: 'NOVA_WEB ' + JSON.stringify(row) }));
    return scenario(item, { ...data, console: logs }, out, PNG, startupOnly);
}

const baseline = synthetic();
check(baseline);
assert.deepEqual(distribution([1, 8, 3, 5]), { n: 4, p50: 3, p95: 8, p99: 8, max: 8 });
let rejected = 0;
function reject(name, alter, subject = baseline, validate = check) {
    const data = structuredClone(subject);
    alter(data);
    assert.throws(() => validate(data), undefined, 'accepted ' + name);
    ++rejected;
}

// Shortened records are admissible only under explicit startup-only verification.
const quick = structuredClone(baseline);
const end = quick.marks[3].at;
quick.marks = [...quick.marks.slice(0, 3), { name: 'quit', at: end }];
quick.events = [...quick.events.slice(0, end), ...quick.events.slice(-3)];
for (const e of quick.events.slice(-3)) e.frame = 3;
Object.assign(quick.events.at(-2), { gameFrames: 3, callbacks: 2, settled: 3 });
quick.dom = [...quick.dom.slice(0, 2), quick.dom.at(-1)];
quick.shots = { first: quick.shots.first, keyDown: quick.shots.keyDown };
check(quick, true);
reject('startup as full interaction', () => {}, quick);
reject('full interaction as startup only', () => {}, baseline, d => check(d, true));

const event = (d, name) => d.events.find(e => e.event === name);
const stage = (d, name, type) => d.events.slice(d.marks.find(m => m.name === name).at).find(e => e.event === type);
reject('incorrect app', d => event(d, 'application').appBuildId = sha('another'));
reject('wrong resource', d => event(d, 'present').revision = sha('q'));
reject('wrong ABI', d => event(d, 'application').abi++);
reject('interrupted frame', d => event(d, 'state').event = 'interrupted');
reject('wrong mode', d => event(d, 'present').managed = true);
reject('untrusted transition', d => d.dom.at(-1).trusted = false);
reject('incorrect keyboard receipt', d => event(d, 'receipt').result = 0);
reject('incorrect pointer', d => event(d, 'pointerdown').x++);
reject('missing pointer coordinates', d => d.events.find(e => e.event === 'input' && e.kind === 2).hasPosition = false);
reject('position on key', d => event(d, 'input').hasPosition = true);
reject('lost keyboard state', d => stage(d, 'holdBoth', 'present').pressed = 0);
reject('lost mouse capture', d => stage(d, 'holdBoth', 'present').captured = 0);
reject('unreleased capture', d => stage(d, 'hidden', 'state').captured = 2);
reject('missing cancellation', d => stage(d, 'hidden', 'state').generation--);
reject('resumed elapsed time', d => {
    for (const type of ['sample', 'present']) stage(d, 'visible', type).elapsedNs = 1000;
});
reject('stale device', d => stage(d, 'restored', 'present').device--);
reject('unrecovered texture', d => stage(d, 'restored', 'present').uploads = 0);
reject('unreleased state', d => event(d, 'release').state = true);
reject('pending source', d => event(d, 'release').sourceReferences = 1);
reject('stale query', d => d.surface.expired = false);
reject('query survived exit', d => d.surface.queryPresent = true);
reject('replaced canvas', d => d.surface.same = false);
reject('wrong screenshot digest', d => d.shots.keyDown.sha256 = d.shots.first.sha256);
reject('wrong GPU pixel', d => event(d, 'present').g = 255);
reject('missed SDK call', d => event(d, 'sample').sdkCalls--);
reject('truncated ordinary frames', d => {
    d.events.splice(-4, 1);
    d.marks.at(-1).at--;
    for (const e of d.events.slice(-3)) e.frame--;
    Object.assign(d.events.at(-2), { gameFrames: 119, callbacks: 118, settled: 119 });
});
reject('unpublished change', d => stage(d, 'keyDown', 'present').phase = 4);
reject('wrong effective frame', d => stage(d, 'afterLoss', 'present').effective--);
reject('wrong callback frequency', d => stage(d, 'keyDown', 'sample').callbackFrequency = 0);
reject('timer regression', d => stage(d, 'keyUp', 'sample').singleTicks = 0);
reject('stale target', d => stage(d, 'small', 'present').targetGeneration--);
reject('no post-recovery input', d => d.marks.splice(-3, 1));
for (const [name, alter] of [
    ['missing response', d => d.traffic.pop()],
    ['missing download', d => d.traffic.splice(-2)],
    ['foreign URL', d => d.traffic[0].url = 'http://example.invalid/index.html'],
    ['wrong MIME', d => d.traffic.find(r => r.url.endsWith('.wasm')).type = 'text/plain'],
    ['wrong digest', d => d.traffic[0].sha256 = pin],
]) reject(name, alter, page, d => network(item, d, origin));

for (const requestedPacks of [[], ['q/onDemand.pack'], ['p/onDemand.pack', 'q/onDemand.pack']]) {
    const logRow = row => ({ text: 'NOVA_WEB ' + JSON.stringify({ frame: 1, nowMs: 1, ...row }) });
    const lazy = { ...page, console: [logRow({ event: 'startup', content: 'on-request' }),
                                     logRow({ event: 'stopped', requestedPacks })],
        traffic: traffic.filter(r => !r.url.endsWith('/onDemand.pack') ||
            requestedPacks.includes(r.url.slice(origin.length + 1))) };
    const validate = data => network(item, data, origin);
    assert.equal(validate(lazy).browserFiles, item.data.size - 2 + requestedPacks.length);
    reject('missing request summary', d => d.console.pop(), lazy, validate);
    reject('missing alternate startup', d => d.traffic = d.traffic.filter(r => !r.url.endsWith('/q/startup.pack')),
           lazy, validate);
    if (requestedPacks.length) {
        reject('missing requested pack', d => d.traffic = d.traffic.filter(r => !r.url.endsWith(requestedPacks[0])),
               lazy, validate);
    } else {
        reject('unreported pack', d => d.traffic = traffic, lazy, validate);
        reject('legacy missing pack', d => delete d.console, lazy, validate);
    }
}

// Exercise both visits and the independent replay checks. Nothing here is executable.
const profile = path.join(out, 'playwright_chromiumdev_profile-fixture');
const log = baseline.events.map(row => ({ text: 'NOVA_WEB ' + JSON.stringify(row) }));
const report = {
    errors: [], origin, tag: item.tag, receipt: pin, version: '1.2.3.4', connected: false, listening: false,
    profile, profileRetained: false, pid: 1, gpu: [{}], product: 'Chrome/1.2.3.4', debugPort: 31338,
    flags: ['--disable-software-rasterizer', '--user-data-dir=' + profile, '--enable-automation',
            '--remote-debugging-address=127.0.0.1', '--remote-debugging-port=0'],
    lifecycle: ['listening', 'launched', 'context-closed', 'disconnected', 'server-closed'],
    visits: ['first', 'repeat'].map((cache, n) => {
        const dir = path.join(out, cache);
        fs.mkdirSync(dir);
        for (const shot of Object.keys(baseline.shots)) {
            const name = shot + '.png';
            fs.copyFileSync(path.join(out, name), path.join(dir, name), fs.constants.COPYFILE_EXCL);
        }
        return {
            ...baseline, ...page, cache, console: log,
            traffic: n ? page.traffic.filter(r => r.source === 'browser') : page.traffic,
            browser: { version: 'WebGL 2.0 Test', renderer: 'ANGLE (Test Only D3D11)',
                       agent: 'Windows NT x Chrome/1', brands: [{ brand: 'Google Chrome', version: '1' }],
                       href: page.url, timeOrigin: n + 1 },
            timing: { navigation: [{ name: page.url, startTime: 0, transferSize: n ? 0 : 1, decodedBodySize: 1 }],
                      resources: [] },
            memory: ['blank', 'changed', 'restored', 'stopped'].map(name => ({ name, usedSize: 1, totalSize: 2 })),
        };
    }),
};
const replay = data => verifyRun(item, out, data, PNG, false);
const stats = replay(report);
const cohort = startupStats(Array.from({ length: 20 }, (_, n) => ({
    tag: item.tag, stats: stats.map(s => ({ ...s, firstDrawMs: n + 1 })),
})));
assert.deepEqual(cohort[item.tag].first.firstDrawMs, { n: 20, p50: 10, p95: 19, p99: 20, max: 20 });
assert.equal(cohort[item.tag].repeat.cacheHits.p50, 1);
assert.equal(cohort[item.tag].first.cacheHits.max, 0);
for (const [name, alter] of [
    ['incorrect Chrome product', d => d.product = 'Chromium/1.2.3.4'],
    ['incorrect Chrome brand', d => d.visits[0].browser.brands[0].brand = 'Chromium'],
    ['incorrect Chrome major', d => d.visits[1].browser.brands[0].version = '2'],
    ['shared port', d => d.debugPort = 31337],
    ['missing loopback', d => d.flags.splice(-2, 1)],
    ['cached first visit', d => d.visits[0].timing.navigation[0].transferSize = 0],
    ['uncached revisit', d => d.visits[1].timing.navigation[0].transferSize = 1],
    ['revisit server traffic only', d => d.visits[1].traffic = d.visits[0].traffic],
    ['cached visit missing', d => d.visits.pop()],
    ['cached instead of first', d => d.visits[0].cache = 'repeat'],
    ['software GPU', d => d.visits[0].browser.renderer = 'ANGLE (SwiftShader D3D11)'],
    ['headless', d => d.flags.push('--headless=new')],
    ['reused document', d => d.visits[1].browser.timeOrigin--],
    ['pending server', d => d.listening = true],
    ['retained profile', d => d.profileRetained = true],
    ['browser still connected', d => d.connected = true],
    ['configuration mismatch', d => d.profile += 'x'],
    ['wrong receipt', d => d.receipt = sha('other build')],
]) reject(name, alter, report, replay);

const variant = structuredClone(item);
variant.tag = 'dev-managed';
const code = fs.readFileSync(path.join(__dirname, '..', 'project', 'Game.cs'), 'utf8');
const changed = sha(code.replace('TargetOpacity = 1.0f', 'TargetOpacity = 0.5f'));
variant.receipt.inputs.project['Game.cs'] = variant.receipt.inputs.sources['project/Game.cs'] = changed;
halfOpacity([variant]);
assert.equal(variant.alpha, 128);
reject('native half-opacity', () => {}, [item], halfOpacity);
reject('combined half-opacity', () => {}, [variant, variant], halfOpacity);
reject('wrong managed source', ([d]) => { d.tag = 'dev-managed'; }, [item], halfOpacity);
const flood = new PNG({ width: 640, height: 360 });
flood.data.fill(Buffer.from([0, 255, 0, 255]));
const solid = PNG.sync.write(flood);
fs.writeFileSync(path.join(out, 'keyDown.png'), solid);
reject('uniform canvas instead of an actual draw', d => d.shots.keyDown.sha256 = sha(solid));
const wrong = fs.readFileSync(path.join(out, 'first.png'));
fs.writeFileSync(path.join(out, 'keyDown.png'), wrong);
reject('wrong composited color despite updated digest', d => d.shots.keyDown.sha256 = sha(wrong));
assert.throws(() => openCase(out, sha('wrong')), /digest mismatch/);
fs.appendFileSync(path.join(app, 'main.js'), 'changed');
assert.throws(() => openCase(out, pin), /digest mismatch/);
console.log('%d invented counterexamples rejected, no browser launched', rejected + 2);

// Launch-pipe readiness does not imply the profile's separate TCP endpoint file is complete.
async function checkPortPublication() {
    const { publishedPort, waitForPort } = require('./run.cjs');
    const endpoint = '/devtools/browser/12345678-9012-4abc-8def-123456789abc';
    const ready = '62001\n' + endpoint;
    const crlf = ready.replace('\n', '\r\n');
    let prefixes = 0;
    for (const sample of [ready, crlf]) {
        for (let size = 0; size < sample.length; ++size) {
            assert.equal(publishedPort(sample.slice(0, size)), null);
            ++prefixes;
        }
        assert.equal(publishedPort(sample), 62001);
        assert.equal(publishedPort(sample + '\r\n'), 62001);
    }
    for (const bad of ['0', '65536', '07000', '62e2', '-3', ' 123', '1.2', 'NaN', '2 3']) {
        assert.throws(() => publishedPort(bad + '\n' + endpoint), /invalid debug port/);
    }
    for (const bad of ['2\n\n', '2\n/devtools/page/12', '2\n/devtools/browser/xyz',
                       '2\n/devtools/browser/1234\n', ready + '0', ready + '\nextra']) {
        assert.throws(() => publishedPort(bad), /endpoint|extra debug port lines/);
    }
    // Model the observed ENOENT and successive short reads without an actual browser or socket.
    const missing = Object.assign(new Error('not published yet'), { code: 'ENOENT' });
    const stream = [missing, '', '62', '62001\n', ready.slice(0, -1), ready];
    const stats = {};
    const readNext = () => {
        const next = stream.shift();
        if (next instanceof Error) throw next;
        return Buffer.from(next);
    };
    assert.equal(await waitForPort(readNext, () => true, stats), 62001);
    assert.deepEqual([stats.attempts, stats.missing, stats.incomplete], [6, 1, 4]);
    assert(stats.elapsedMs > 0 && stats.timeoutMs === 15000);
    const denied = Object.assign(new Error('denied'), { code: 'EACCES' });
    await assert.rejects(waitForPort(() => { throw denied; }, () => true, {}), error => error === denied);
    await assert.rejects(waitForPort(() => Buffer.from('0\n'), () => true, {}), /invalid debug port/);
    const closed = {};
    await assert.rejects(waitForPort(() => Buffer.from(ready), () => false, closed), /disconnected/);
    assert.equal(closed.attempts, 0);
    const pending = {};
    await assert.rejects(waitForPort(() => Buffer.from('62'), () => true, pending, 50), /timed out/);
    assert(pending.elapsedMs >= pending.timeoutMs && pending.incomplete >= 1);
    console.log('%d port-record prefixes deferred, publication, malformed data, timeout and disconnect checked', prefixes);
}
checkPortPublication().catch(error => { console.error(error); process.exitCode = 1; });
