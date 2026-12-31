// Offline checks for the installed Web application. No browser or application code runs here.
'use strict';

const assert = require('node:assert/strict');
const { createHash } = require('node:crypto');
const fs = require('node:fs');
const path = require('node:path');
const { parseArgs } = require('node:util');
const { brotliCompressSync, constants } = require('node:zlib');

const sha = data => createHash('sha256').update(data).digest('hex');
const read = p => fs.readFileSync(p);
const write = (p, value) => fs.writeFileSync(p, JSON.stringify(value, null, 2) + '\n', { flag: 'wx' });
const mime = name => ({
    '.html': 'text/html', '.js': 'text/javascript', '.mjs': 'text/javascript',
    '.wasm': 'application/wasm', '.json': 'application/json', '.webmanifest': 'application/manifest+json',
}[path.extname(name)] || 'application/octet-stream');

function absolute(value) {
    assert(value && path.isAbsolute(value), 'expected absolute path: ' + value);
    return fs.realpathSync.native(value);
}

function pinned(file, expected) {
    assert.match(expected, /^[0-9a-f]{64}$/);
    assert(fs.lstatSync(file).isFile(), 'expected regular file: ' + file);
    const bytes = read(file);
    assert.equal(sha(bytes), expected, 'digest mismatch: ' + file);
    return bytes;
}

function inventory(root, dir = '') {
    const names = [];
    const folder = path.join(root, dir);
    assert(fs.lstatSync(folder).isDirectory(), 'expected directory: ' + folder);
    for (const item of fs.readdirSync(folder, { withFileTypes: true })) {
        const name = dir + item.name;
        if (item.isDirectory()) names.push(...inventory(root, name + '/'));
        else {
            assert(item.isFile(), 'unexpected link or special file: ' + name);
            names.push(name);
        }
    }
    return names.sort();
}

// Pin before parsing the receipt. Enumerate real paths, never read paths supplied by the receipt.
function openCase(folder, pin) {
    folder = absolute(folder);
    const receipt = JSON.parse(pinned(path.join(folder, 'receipt.json'), pin));
    const { target, profile, language, entry, files, buildId, sdkBuildId } = receipt;
    assert.equal(target, 'web');
    assert.deepEqual([receipt.schema, receipt.backend, receipt.linked], ['nova.platform.app.v1', 'webgl2', true]);
    const inputs = receipt.inputs;
    // The builder publishes the sorted, compact ASCII form used for the code identity.
    assert.equal(sha(JSON.stringify(inputs)), buildId, 'application inputs changed');
    assert.deepEqual([inputs.target, inputs.profile, inputs.language, inputs.languageBuildId],
                     [target, profile, language, sdkBuildId]);
    assert.deepEqual(inputs.content, receipt.content);
    assert(['development', 'shipping'].includes(profile) && ['native', 'managed'].includes(language),
           'unexpected platform variant');
    assert.equal(entry, 'index.html');
    assert.equal(receipt.languageBuildId, sdkBuildId, 'language SDK identity mismatch');
    assert([buildId, sdkBuildId].every(x => typeof x === 'string' && /^[0-9a-f]{64}$/.test(x)), 'invalid build identity');
    const app = path.join(folder, 'app');
    const names = inventory(app);
    assert.deepEqual(names, Object.keys(files).sort(), 'application inventory mismatch');
    const data = new Map(names.map(name => [name, pinned(path.join(app, name), files[name])]));
    const required = [entry, 'main.js', 'bootstrap.js'];
    for (const directory of ['p', 'q']) {
        for (const name of ['catalog.json', 'delivery.json', 'startup.pack', 'onDemand.pack']) {
            required.push(directory + '/' + name);
        }
    }
    if (language === 'managed') required.push('_framework/dotnet.js');
    else {
        required.push('nova.js', 'nova.wasm');
        assert(!names.some(name => name.startsWith('_framework/')), 'managed runtime in native package');
    }
    for (const name of required) assert(data.get(name)?.length > 0, 'missing installed file: ' + name);
    const packages = ['p', 'q'].map(x => JSON.parse(data.get(x + '/delivery.json')));
    assert.equal(packages[0].buildId, packages[1].buildId);
    assert.equal(packages[0].compatibility, packages[1].compatibility);
    assert.equal(packages[0].abi, packages[1].abi);
    assert.equal(packages[0].abi, profile === 'development' ? 1 : 3);
    assert.equal(inputs.abi, packages[0].abi);
    assert.notEqual(packages[0].contentRevision, packages[1].contentRevision, 'same content revision');
    for (const [index, pkg] of packages.entries()) {
        const dir = index === 0 ? 'p/' : 'q/';
        assert.deepEqual([pkg.target, pkg.profile], [target, profile]);
        assert.deepEqual(receipt.content[dir[0]], {
            delivery: files[dir + 'delivery.json'], buildId: pkg.buildId,
            compatibility: pkg.compatibility, contentRevision: pkg.contentRevision,
        });
        if (profile === 'shipping') {
            assert(!pkg.sourceMap && !data.has(dir + 'sources.json'), 'shipping contained a development source map');
        }
        assert.equal(pkg.contentRevision, files[dir + 'catalog.json']);
        assert.equal(pkg.catalog.sha256, pkg.contentRevision);
        for (const key of ['startup', 'onDemand']) {
            const name = dir + key + '.pack';
            assert.equal(pkg.packs[key].sha256, files[name]);
            assert.equal(pkg.packs[key].size, data.get(name).length);
        }
    }
    const tag = (profile === 'development' ? 'dev' : 'ship') + '-' + language;
    return { folder, pin, receipt, data, required, packages, tag, alpha: 255 };
}

// Diagnostic for the isolated C# change. Never change the expectations of the four-case run.
function halfOpacity(cases) {
    assert(cases.length === 1 && cases[0].tag === 'dev-managed', 'expected a single managed development diagnostic');
    const item = cases[0];
    const reference = read(path.join(__dirname, '..', 'project', 'Game.cs')).toString('utf8');
    const before = 'TargetOpacity = 1.0f';
    assert.equal(reference.split(before).length, 2, 'unexpected reference project');
    const digest = sha(reference.replace(before, 'TargetOpacity = 0.5f'));
    assert.equal(item.receipt.inputs.project['Game.cs'], digest, 'wrong half-opacity game');
    assert.equal(item.receipt.inputs.sources['project/Game.cs'], digest);
    item.alpha = 128;
}

function args(run) {
    const string = { type: 'string' };
    const many = { type: 'string', multiple: true };
    const { values } = parseArgs({ options: {
        case: many, pin: many, pngjs: string, output: string, 'variant-half': { type: 'boolean' },
        'startup-only': { type: 'boolean' },
        ...run ? { chrome: string, playwright: string, repeat: string }
               : { sha256: string },
    } });
    assert([1, 4].includes(values.case?.length) && values.case.length === values.pin?.length,
           'pass one or four --case <folder> --pin <sha256> pairs');
    const cases = values.case.map((folder, i) => openCase(folder, values.pin[i]));
    if (values['variant-half']) halfOpacity(cases);
    assert.equal(new Set(cases.map(x => x.tag)).size, cases.length, 'duplicate variant');
    for (const item of cases) {
        const first = cases[0].receipt.inputs;
        assert.equal(item.receipt.inputs.kit, first.kit, 'different installed kits');
        assert.deepEqual(item.receipt.inputs.project, first.project, 'different game sources');
    }
    assert.equal(new Set(cases.map(x => x.receipt.sdkBuildId)).size, 1, 'mixed language SDK identities');
    assert(values.output && path.isAbsolute(values.output), 'expected absolute --output');
    const pngjs = absolute(values.pngjs);
    const { PNG } = require(pngjs);
    return { ...values, cases, PNG, pngjs };
}

function parseEvent(text) {
    const match = /^(?:WASM: )?NOVA_WEB (.+)$/.exec(text);
    if (!match) return null;
    const row = JSON.parse(match[1]);
    assert(typeof row.event === 'string' && Number.isFinite(row.nowMs) && row.nowMs >= 0 &&
           Number.isSafeInteger(row.frame) && row.frame >= 0, 'invalid host event');
    return row;
}

function distribution(values) {
    const sorted = values.slice().sort((a, b) => a - b);
    assert(sorted.length && sorted.every(x => Number.isFinite(x) && x >= 0), 'missing or invalid samples');
    const p = q => sorted[Math.ceil(q * sorted.length) - 1];
    return { n: sorted.length, p50: p(0.5), p95: p(0.95), p99: p(0.99), max: sorted.at(-1) };
}

// Each browser contributes one independently launched first visit and its adjacent revisit.
function startupStats(runs) {
    const groups = {};
    for (const { tag, stats } of runs) {
        const group = groups[tag] ??= { first: [], repeat: [] };
        for (const visit of stats) group[visit.cache].push(visit);
    }
    const fields = ['firstDrawMs', 'firstInputMs', 'inputToDrawMs', 'inputToScreenshotMs', 'navigationToScreenshotMs',
                    'responseBodyBytes', 'timingTransferBytes', 'cacheHits'];
    for (const group of Object.values(groups)) {
        for (const [cache, visits] of Object.entries(group)) {
            group[cache] = Object.fromEntries(fields.map(key => [key, distribution(visits.map(v => v[key]))]));
        }
    }
    return groups;
}

function network(item, visit, origin) {
    const { required, data, receipt } = item;
    assert.equal(visit.url, origin + '/' + receipt.entry);
    const sources = new Map();
    let sent = 0;
    for (const row of visit.traffic) {
        const url = new URL(row.url);
        const name = decodeURIComponent(url.pathname.slice(1));
        assert.equal(url.origin, origin);
        assert.equal(row.method, 'GET');
        if (name === 'favicon.ico' && row.status === 204 && row.bytes === 0) continue;
        assert(data.has(name), 'unlisted request: ' + name);
        assert.equal(row.status, 200, 'download failure: ' + name);
        assert.equal(row.type, mime(name));
        assert.equal(row.bytes, data.get(name).length);
        assert.equal(row.sha256, receipt.files[name]);
        const count = sources.get(name) || { browser: 0, server: 0 };
        assert(['browser', 'server'].includes(row.source));
        count[row.source]++;
        if (row.source === 'server') sent += row.bytes;
        sources.set(name, count);
    }
    const first = visit.cache === 'first';
    for (const [name, count] of sources) {
        assert(count.browser > 0 && (!first || count.server === count.browser),
               'unmatched download: ' + name);
    }
    // Both exercises switch from P to Q. Both startup groups are required.
    // Historical hosts fetched both optional packs too. New hosts report the
    // exact subset requested, independently of the complete deployment above.
    const optional = ['p/onDemand.pack', 'q/onDemand.pack'];
    const events = (visit.console || []).map(e => parseEvent(e.text)).filter(Boolean);
    if (events.some(e => e.event === 'startup' && e.content === 'on-request')) {
        const packs = only(events, 'stopped').requestedPacks;
        assert(Array.isArray(packs), 'missing requested packs');
        assert.deepEqual([...packs].sort(), optional.filter(name => sources.has(name)), 'pack traffic mismatch');
    } else {
        for (const name of optional) assert(sources.has(name), 'missing request: ' + name);
    }
    for (const name of required) {
        if (!optional.includes(name)) assert(sources.has(name), 'missing request: ' + name);
    }
    const wasm = [...sources.keys()].filter(x => x.endsWith('.wasm'));
    if (first || receipt.language === 'native') assert(wasm.length, 'missing WebAssembly responses');
    if (receipt.language === 'managed') {
        assert(!sources.has('nova.wasm'), 'native program used for managed case');
        if (first) {
            for (const name of ['dotnet.native', 'NovaBrowser', 'System.Private.CoreLib']) {
                assert(wasm.some(x => x.startsWith('_framework/' + name + '.')), 'missing runtime file: ' + name);
            }
            assert.deepEqual(wasm.sort(), [...data.keys()].filter(x => x.endsWith('.wasm')).sort(),
                             'unexpected WebAssembly deployment or response list');
        }
    }
    const localFiles = [...sources.values()].filter(count => !count.server).length;
    return { responseBodyBytes: sent, browserFiles: sources.size, wasm: wasm.sort(), localFiles };
}

// Compress the exact set of WASM responses from first visits, once per unique digest.
// Do this after Chrome closes. Never charge this offline work to a browser startup.
const compressed = new Map();
function packageStats(item, visits) {
    const names = visits[0].wasm;
    for (const visit of visits) assert.deepEqual(visit.wasm, names, 'different first-visit WASM inventories');
    const files = {};
    let wasmBytes = 0, brotliBytes = 0, deployedBytes = 0, uncompressedBytes = 0;
    for (const [name, data] of item.data) {
        deployedBytes += data.length;
        if (!/\.(gz|br)$/.test(name)) uncompressedBytes += data.length;
    }
    for (const name of names) {
        const data = item.data.get(name);
        const digest = sha(data);
        if (!compressed.has(digest)) {
            const bytes = brotliCompressSync(data, { params: {
                [constants.BROTLI_PARAM_QUALITY]: 11, [constants.BROTLI_PARAM_LGWIN]: 22,
            } });
            compressed.set(digest, { bytes: bytes.length, sha256: sha(bytes) });
        }
        const br = compressed.get(digest);
        files[name] = { bytes: data.length, sha256: digest, brotli: br };
        wasmBytes += data.length;
        brotliBytes += br.bytes;
    }
    return {
        receipt: item.pin, buildId: item.receipt.buildId, sdkBuildId: item.receipt.sdkBuildId,
        deployedBytes, uncompressedBytes, wasmBytes, brotliBytes, files,
        brotli: { version: process.versions.brotli, quality: 11, lgwin: 22 },
    };
}

// RGBA8, SrcAlpha over opaque black. TargetOpacity 0.5 quantizes to 128 in Game.cs.
const pixel = (outfit, alpha) => outfit ? [0, alpha, 0, 255] : [alpha, 0, 0, 255];

function checkImage(PNG, dir, shot, name, expected, alpha) {
    const image = PNG.sync.read(pinned(path.join(dir, name + '.png'), shot.sha256));
    assert.equal(image.width, shot.viewport.width);
    assert.equal(image.height, shot.viewport.height);
    const { left, top, width, height } = shot.rect;
    assert(Math.round(width) === shot.width && Math.round(height) === shot.height);
    assert(width > 0 && height > 0 && left >= 0 && top >= 0 &&
           left + width <= image.width && top + height <= image.height, 'canvas not visible');
    // The shared project draws one square, half the shorter side, over opaque black.
    // Test both its interior and the clear area after layout and browser compositing.
    const side = Math.min(width, height) / 2;
    for (const dx of [-0.6, -0.4, 0, 0.4, 0.6]) {
        for (const dy of [-0.6, -0.4, 0, 0.4, 0.6]) {
            const x = Math.floor(left + width / 2 + dx * side);
            const y = Math.floor(top + height / 2 + dy * side);
            const offset = 4 * (y * image.width + x);
            const inside = Math.max(Math.abs(dx), Math.abs(dy)) < 0.5;
            const color = inside ? pixel(expected, alpha) : [0, 0, 0, 255];
            assert.deepEqual([...image.data.subarray(offset, offset + 4)], color,
                             'composited pixel mismatch: ' + name + ' at (' + x + ', ' + y + ')');
        }
    }
}

function only(rows, name) {
    const entries = rows.filter(e => e.event === name);
    assert.equal(entries.length, 1, 'expected exactly one ' + name);
    return entries[0];
}

function frames(item, events) {
    const samples = [];
    const presents = [];
    const { packages } = item;
    let active = false;
    let lastTime = 0;
    for (const e of events) {
        assert(e.nowMs + 0.001 >= lastTime, 'nonmonotonic event time: ' + e.event);
        lastTime = e.nowMs;
        if (e.event === 'state') {
            active = e.active;
            assert.equal(active, e.focused && !e.suspended);
        }
        if (e.event === 'sample') {
            assert(active, 'frame while suspended');
            assert.equal(typeof e.readback, 'boolean');
            assert(Number.isFinite(e.cpuMs) && e.cpuMs >= 0 && Number.isSafeInteger(e.elapsedNs) && e.elapsedNs >= 0);
            assert.equal(e.sdkCalls, e.frame * 8);
            assert.equal(e.batched, e.frame * 3);
            assert.equal(e.copiedBytes, e.frame * 24);
            const prev = samples.at(-1);
            assert(Number.isSafeInteger(e.batchFrequency) && e.batchFrequency > 0);
            assert(Number.isSafeInteger(e.callbackFrequency) && e.callbackFrequency > 0);
            if (prev) {
                assert.equal(e.batchFrequency, prev.batchFrequency);
                assert.equal(e.callbackFrequency, prev.callbackFrequency);
            } else assert.equal(e.callbackTicks, 0);
            for (const key of ['emptyTicks', 'singleTicks', 'batchTicks', 'callbackTicks',
                               'managedBytes', 'gc0', 'gc1', 'gc2']) {
                assert(Number.isSafeInteger(e[key]) && e[key] >= (prev?.[key] || 0), 'invalid ' + key);
            }
            samples.push(e);
        }
        assert.equal(e.frame, samples.length, 'unexpected frame: ' + e.event);
        if (e.event !== 'present') continue;
        const pkg = packages[e.outfit];
        assert(pkg && e.outfit === e.version && [0, 1].includes(e.desired));
        assert.equal(e.build, pkg.buildId);
        assert.equal(e.revision, pkg.contentRevision);
        assert.equal(e.elapsedNs, samples.at(-1).elapsedNs);
        assert.deepEqual([e.r, e.g, e.b, e.a], pixel(e.outfit, item.alpha), 'readback pixel mismatch');
        assert.equal(e.alpha, item.alpha);
        assert.equal(e.managed, item.receipt.language === 'managed');
        for (const key of ['sdkCalls', 'batched', 'copiedBytes', 'managedBytes', 'gc0', 'gc1', 'gc2',
                           'batchTicks', 'batchFrequency', 'emptyTicks', 'singleTicks', 'callbackTicks',
                           'callbackFrequency']) assert.equal(e[key], samples.at(-1)[key]);
        assert.equal(e.callbacks, e.frame - 1);
        assert.equal(e.settled, e.callbacks);
        for (const field of ['mount', 'device', 'targetGeneration', 'submission', 'present', 'token',
                              'batchFrequency', 'generation']) {
            assert(Number.isSafeInteger(e[field]) && e[field] > 0, 'invalid ' + field);
        }
        for (const field of ['gc0', 'gc1', 'gc2', 'managedBytes', 'batchTicks', 'texturePeak',
                              'stagingPeak', 'assetPeak', 'uploads']) {
            assert(Number.isSafeInteger(e[field]) && e[field] >= 0, 'invalid ' + field);
        }
        const previous = presents.at(-1);
        if (previous) {
            assert(e.nowNs >= previous.nowNs && e.batchTicks >= previous.batchTicks, 'counter regression');
            if (previous.device === e.device) {
                assert(e.submission > previous.submission && e.token > previous.token, 'stale submission');
            }
            if (previous.outfit !== e.outfit) {
                assert(e.mount > previous.mount && e.changeSerial > 0, 'stale content generation');
                assert.deepEqual([e.phase, e.changeStatus, e.changeFault, e.effective], [5, 0, 0, e.frame],
                                 'no publication at observed change');
            }
        }
        presents.push(e);
    }
    assert.deepEqual(samples.filter(e => e.readback).map(x => x.frame), presents.map(x => x.frame));
    assert.equal(presents[0].frame, 1);
    assert.equal(presents[0].elapsedNs, 0);
    return { presents, samples };
}

const quick = ['first', 'keyDown', 'keyUp'];
const full = ['small', 'mouseDown', 'mouseUp', 'holdKey', 'holdBoth', 'hidden', 'visible',
              'staleRelease', 'large', 'afterHide', 'releaseKey', 'lost', 'restored', 'afterLoss', 'releaseMouse'];
const sequence = startupOnly => [...quick, ...startupOnly ? [] : full, 'quit'];

function scenario(item, visit, dir, PNG, startupOnly) {
    assert.deepEqual(visit.errors, []);
    assert(!visit.console.some(e => /GL_INVALID_|GL_OUT_OF_MEMORY|uncaught (?:error|exception)/i.test(e.text)),
           'driver or application diagnostics');
    const events = visit.console.map(e => parseEvent(e.text)).filter(Boolean);
    assert(!events.some(e => ['error', 'stopInputError', 'interrupted'].includes(e.event)),
           'host error or interrupted frame in the between-frame exercise');
    assert(!visit.console.some(e => e.type === 'error'), 'console error');
    const { presents, samples } = frames(item, events);
    if (!startupOnly) assert(samples.some(s => s.frame >= 120 && !s.readback), 'missing ordinary frame at or after 120');
    const { marks, shots, dom, surface } = visit;
    assert.deepEqual(marks.map(x => x.name), sequence(startupOnly));
    const parts = {};
    for (const [i, mark] of marks.entries()) {
        const end = marks[i + 1]?.at ?? events.length;
        assert(Number.isInteger(mark.at) && mark.at >= 0 && mark.at <= end && end <= events.length);
        parts[mark.name] = events.slice(mark.at, end);
    }
    assert.equal(marks[0].at, 0);
    const app = only(events, 'application');
    assert.equal(app.appBuildId, item.receipt.buildId);
    assert.equal(app.abi, item.packages[0].abi);
    assert(app.runtime > 0 && app.generation > 0 && app.status === 0 && app.frame === 0);
    assert.equal(only(parts.first, 'application'), app);
    const boot = only(events, 'startup');
    assert.equal(boot.language, item.receipt.language);
    assert.equal(boot.profile, item.tag.split('-')[0]);
    assert.deepEqual([boot.width, boot.height, boot.dpr], [640, 360, 1]);
    assert.equal(only(parts.first, 'startup'), boot);
    assert.equal(only(parts.quit, 'quit').reason, 'button');
    const release = only(parts.quit, 'release');
    assert.deepEqual([release.status, release.runtime, release.display, release.state], [0, 0, false, false]);
    assert.deepEqual([release.gameFrames, release.callbacks, release.settled, release.cancelled, release.sourceReferences],
                     [samples.length, samples.length - 1, samples.length, 1, 0]);
    const stopped = only(parts.quit, 'stopped');
    assert.deepEqual([stopped.ok, stopped.status], [true, 0]);
    assert.deepEqual(events.slice(-3).map(e => e.event), ['quit', 'release', 'stopped']);
    assert.equal(surface.same, true);
    assert.equal(surface.quitDisabled, true);
    assert.equal(surface.status, '已退出');
    assert(surface.raf[1] > surface.raf[0] && surface.nowMs >= stopped.nowMs, 'missing post-exit observation');

    const dev = item.receipt.profile === 'development';
    assert.equal(surface.queryPresent, false);
    assert.equal(surface.expired, dev ? true : null);
    const inputs = events.filter(e => e.event === 'input');
    const results = events.filter(e => e.event === 'receipt');
    const kinds = startupOnly ? [0, 1] : [0, 1, 2, 3, 0, 2, 0, 1, 2, 3];
    assert.deepEqual(inputs.map(e => e.kind), kinds);
    assert.deepEqual(results.map(e => e.serial), inputs.map(e => e.serial));
    assert.equal(new Set(inputs.map(e => e.serial)).size, kinds.length);
    const present = name => parts[name].findLast(e => e.event === 'present');
    function edge(name, kind, outfit, pressed, captured) {
        const part = parts[name];
        const source = only(part, ['keydown', 'keyup', 'pointerdown', 'pointerup'][kind]);
        const input = only(part, 'input');
        const ack = only(part, 'receipt');
        const draw = present(name);
        assert.equal(input.kind, kind);
        assert.equal(input.code, Math.floor(kind / 2));
        if (Object.hasOwn(input, 'hasPosition')) {
            assert.equal(input.hasPosition, kind >= 2);
            if (kind < 2) assert.deepEqual([input.x, input.y], [0, 0]);
        }
        assert.equal(input.serial, ack.serial);
        assert.equal(ack.result, 2);
        assert.equal(ack.deliveredFrame, input.frame + 1);
        assert.equal(ack.deliveredFrame, ack.frame);
        assert.equal(draw.generation, input.generation);
        assert.equal(part.find(e => e.event === 'present' && e.frame === ack.frame)?.edges, 1);
        assert.deepEqual([draw.outfit, draw.desired, draw.pressed, draw.captured], [outfit, outfit, pressed, captured]);
        if (kind < 2) assert.equal(source.code, 'Space');
        else {
            assert.equal(source.pointerType, 'mouse');
            assert.equal(source.x, Math.floor((source.clientX - source.left) * source.width / source.cssWidth));
            assert.equal(source.y, Math.floor((source.clientY - source.top) * source.height / source.cssHeight));
            assert.deepEqual([source.x, source.y, source.width, source.height],
                             [input.x, input.y, draw.width, draw.height]);
        }
    }
    edge('keyDown', 0, 1, 1, 0);
    edge('keyUp', 1, 1, 0, 0);
    const images = { first: 0, keyDown: 1 };
    if (!startupOnly) {
        edge('mouseDown', 2, 0, 0, 2);
        edge('mouseUp', 3, 0, 0, 0);
        edge('holdKey', 0, 1, 1, 0);
        edge('holdBoth', 2, 0, 1, 2);
        edge('afterHide', 0, 1, 1, 0);
        edge('releaseKey', 1, 1, 0, 0);
        edge('afterLoss', 2, 0, 0, 2);
        edge('releaseMouse', 3, 0, 0, 0);
        const first = present('first');
        const small = present('small');
        const large = present('large');
        for (const [name, w, h] of [['small', 512, 288], ['large', 640, 360]]) {
            const changed = only(parts[name], 'resize');
            const draw = present(name);
            assert.deepEqual([changed.width, changed.height, draw.width, draw.height, draw.device],
                             [w, h, w, h, first.device]);
        }
        assert(first.targetGeneration < small.targetGeneration && small.targetGeneration < large.targetGeneration);
        assert.equal(only(parts.hidden, 'visibilitychange').hidden, true);
        assert.equal(only(parts.visible, 'visibilitychange').hidden, false);
        only(parts.hidden, 'blur');
        only(parts.visible, 'focus');
        only(parts.lost, 'webglcontextlost');
        only(parts.restored, 'webglcontextrestored');
        for (const [pause, resume, held] of [['hidden', 'visible', 'holdBoth'], ['lost', 'restored', 'releaseKey']]) {
            const suspended = parts[pause].findLast(e => e.event === 'state');
            const awake = parts[resume].findLast(e => e.event === 'state');
            const draw = present(resume);
            assert.deepEqual([suspended.active, suspended.suspended, suspended.focused, suspended.pressed,
                              suspended.captured], [false, true, false, 0, 0]);
            assert(suspended.generation > present(held).generation, 'old input generation still valid');
            assert.deepEqual([awake.active, awake.flags, awake.frame, draw.frame, draw.elapsedNs,
                              draw.pressed, draw.captured], [true, 11, suspended.frame, suspended.frame + 1, 0, 0, 0]);
            assert.equal(draw.generation, awake.generation);
            assert.equal(draw.revision, present(held).revision);
            assert.equal(draw.mount, present(held).mount);
        }
        assert.equal(present('visible').device, small.device);
        assert.notEqual(present('restored').device, large.device);
        assert(present('restored').uploads > 0);
        assert.equal(present('restored').targetGeneration, large.targetGeneration);
        assert(!parts.staleRelease.some(e => ['input', 'receipt', 'keyup', 'pointerup'].includes(e.event)));
        assert.deepEqual(dom.filter(d => d.type === 'visibilitychange').map(d => d.hidden), [true, false]);
        assert.deepEqual(dom.filter(d => d.type.startsWith('webgl')).map(d => d.type),
                         ['webglcontextlost', 'webglcontextrestored']);
        Object.assign(images, { small: 1, mouseDown: 0, holdBoth: 0, visible: 0,
                               large: 0, afterHide: 1, restored: 1, afterLoss: 0 });
    }
    assert(dom.every(d => d.trusted), 'synthetic browser event');
    assert.deepEqual(dom.filter(d => d.type === 'keydown').map(d => d.code), startupOnly ? ['Space'] : ['Space', 'Space', 'Space']);
    const pointers = dom.filter(d => d.type === 'pointerdown' && d.target === 'canvas');
    const accepted = events.filter(d => d.event === 'pointerdown');
    assert.equal(pointers.length, startupOnly ? 0 : 3);
    assert.deepEqual(pointers.map(d => [d.x, d.y]), accepted.map(d => [d.clientX, d.clientY]));
    assert(dom.some(d => d.type === 'click' && d.target === 'quit'));
    assert.deepEqual(Object.keys(shots), Object.keys(images));
    for (const [name, outfit] of Object.entries(images)) {
        const draw = present(name);
        const shot = shots[name];
        assert.equal(draw.outfit, outfit);
        assert.deepEqual([shot.width, shot.height, shot.same, shot.error, shot.visible],
                         [draw.width, draw.height, true, 0, true]);
        assert(shot.beforeMs + 0.001 >= draw.nowMs && shot.beforeMs <= shot.afterMs && shot.afterMs <= stopped.nowMs);
        assert.equal(shot.queryPresent, dev);
        if (dev) {
            const view = shot.snapshot;
            assert(view.runtime > 0 && view.generation > 0 && shot.frozen && view.active && view.frame >= draw.frame);
            assert.deepEqual([view.runtime, view.generation, view.device, view.targetGeneration, view.width, view.height,
                              view.outfit, view.desired], [app.runtime, app.generation,
                              draw.device, draw.targetGeneration, draw.width, draw.height, outfit, outfit]);
        } else assert.equal(shot.snapshot, undefined);
        checkImage(PNG, dir, shot, name, outfit, item.alpha);
    }
    const slow = samples.filter(e => !e.readback);
    const latest = samples.at(-1);
    const finalDraw = presents.at(-1);
    function costs(field, frequency = 'batchFrequency', skip = 0) {
        const values = samples.slice(skip).map((s, i) =>
            (s[field] - (samples[i + skip - 1]?.[field] || 0)) * 1000 / s[frequency]);
        return { ...distribution(values), frequency: latest[frequency], zeroTicks: values.filter(v => v === 0).length };
    }
    const firstKey = only(parts.keyDown, 'keydown');
    const changed = parts.keyDown.find(e => e.event === 'present' && e.outfit === 1 && e.desired === 1);
    assert(shots.first.afterMs <= firstKey.nowMs + 0.001 && firstKey.nowMs <= changed.nowMs);
    return {
        firstDrawMs: presents[0].nowMs, firstInputMs: firstKey.nowMs,
        inputToDrawMs: changed.nowMs - firstKey.nowMs,
        inputToScreenshotMs: shots.keyDown.afterMs - firstKey.nowMs,
        navigationToScreenshotMs: shots.keyDown.afterMs,
        tickMs: slow.length ? distribution(slow.map(e => e.cpuMs)) : null,
        tickWithReadbackMs: distribution(samples.filter(e => e.readback).map(e => e.cpuMs)),
        sdkEmptyMs: costs('emptyTicks'), sdkSingleMs: costs('singleTicks'), sdkBatchMs: costs('batchTicks'),
        sdkCallbackMs: costs('callbackTicks', 'callbackFrequency', 1),
        sampleFrame: latest.frame, sdkCalls: latest.sdkCalls, callbacks: release.callbacks,
        copiedBytes: latest.copiedBytes, batched: latest.batched, batchMs: latest.batchTicks * 1000 / latest.batchFrequency,
        managedBytes: latest.managedBytes, gc: [latest.gc0, latest.gc1, latest.gc2],
        texturePeak: finalDraw.texturePeak, stagingPeak: finalDraw.stagingPeak, assetPeak: finalDraw.assetPeak,
    };
}

function verifyRun(item, dir, report, PNG, startupOnly) {
    assert.deepEqual(report.errors, []);
    assert.equal(report.receipt, item.pin);
    assert.equal(report.tag, item.tag);
    assert.match(report.origin, /^http:\/\/127\.0\.0\.1:[0-9]+$/);
    assert.match(report.version, /^\d+\.\d+\.\d+\.\d+$/);
    assert(!report.flags.some(x => /^--(headless|disable-gpu$|no-sandbox|enable-unsafe-swiftshader)/.test(x)));
    assert.equal(report.product, 'Chrome/' + report.version);
    assert(Number.isInteger(report.debugPort) && report.debugPort > 0 && report.debugPort <= 65535);
    assert.notEqual(report.debugPort, Number(new URL(report.origin).port));
    for (const flag of ['--enable-automation', '--remote-debugging-address=127.0.0.1', '--remote-debugging-port=0']) {
        assert(report.flags.includes(flag), 'missing launch flag ' + flag);
    }
    assert.equal(report.connected, false);
    assert.equal(report.listening, false);
    assert.equal(report.profileRetained, false, 'temporary Chrome profile left behind');
    assert(Number.isInteger(report.pid) && report.pid > 0 && report.gpu.length, 'missing process or GPU');
    assert.equal(report.flags.filter(x => x.startsWith('--user-data-dir=')).length, 1);
    assert(report.flags.includes('--user-data-dir=' + report.profile));
    assert(path.isAbsolute(report.profile) && path.basename(report.profile).startsWith('playwright_chromiumdev_profile-'));
    assert(report.flags.includes('--disable-software-rasterizer'));
    assert.deepEqual(report.lifecycle, ['listening', 'launched', 'context-closed', 'disconnected', 'server-closed']);
    assert.deepEqual(report.visits.map(v => v.cache), ['first', 'repeat']);
    return report.visits.map(visit => {
        const { renderer, version, agent, brands, href, timeOrigin } = visit.browser;
        assert(brands.some(x => x.brand === 'Google Chrome' && x.version === report.version.split('.')[0]),
               'missing matching Google Chrome brand');
        assert.match(version, /^WebGL 2\.0/);
        assert.match(agent, /Windows NT .+Chrome\/[0-9]+/);
        assert(!/Headless|Edg\/|OPR\//i.test(agent));
        assert.match(renderer, /^ANGLE \(.+(?:D3D11|D3D12|Vulkan)/i);
        assert(!/swiftshader|software|basic render|llvmpipe|warp/i.test(renderer));
        assert.equal(renderer, report.visits[0].browser.renderer);
        assert.equal(href, visit.url);
        assert(timeOrigin > 0 && (visit.cache === 'first' || timeOrigin > report.visits[0].browser.timeOrigin));
        assert.equal(visit.timing.navigation.length, 1);
        const navigation = visit.timing.navigation[0];
        assert.equal(navigation.name, visit.url);
        assert.equal(navigation.startTime, 0);
        const resources = [navigation, ...visit.timing.resources];
        assert(resources.every(e => Number.isFinite(e.transferSize) && e.transferSize >= 0));
        assert.deepEqual(visit.memory.map(e => e.name), ['blank', 'changed', ...startupOnly ? [] : ['restored'], 'stopped']);
        assert(visit.memory.every(e => e.usedSize > 0 && e.totalSize >= e.usedSize));
        const traffic = network(item, visit, report.origin);
        traffic.timingTransferBytes = resources.reduce((n, e) => n + e.transferSize, 0);
        traffic.cacheHits = resources.filter(e => e.transferSize === 0 && e.decodedBodySize > 0).length;
        if (visit.cache === 'first') {
            assert.equal(traffic.cacheHits, 0, 'cached response on first visit');
            assert(traffic.responseBodyBytes > 0 && navigation.transferSize > 0);
        } else {
            assert(traffic.cacheHits > 0 && traffic.localFiles > 0, 'no local cache evidence on revisit');
            assert.equal(navigation.transferSize, 0, 'new document not served from cache');
        }
        traffic.jsHeapPeakObservedBytes = Math.max(...visit.memory.map(e => e.usedSize));
        const stats = scenario(item, visit, path.join(dir, visit.cache), PNG, startupOnly);
        return { cache: visit.cache, renderer, ...traffic, ...stats };
    });
}

function verify(options, expected) {
    const { cases, output, PNG } = options;
    const report = JSON.parse(pinned(path.join(output, 'summary.json'), expected));
    assert.deepEqual(report.errors, []);
    assert.equal(report.startupOnly, !!options['startup-only'], 'startup runs must be selected explicitly');
    assert.equal(report.variantHalf, !!options['variant-half'], 'variant must be selected explicitly');
    for (const file of [__filename, require.resolve('./run.cjs')]) {
        const original = Object.entries(report.tools).filter(([p]) => path.basename(p) === path.basename(file));
        assert.equal(original.length, 1);
        assert.equal(original[0][1], sha(read(file)), 'different driver source: ' + file);
    }
    assert(Number.isSafeInteger(report.repeat) && report.repeat >= 1);
    assert.equal(report.runs.length, cases.length * report.repeat);
    const profiles = new Set();
    const rows = [];
    for (const item of cases) {
        for (let i = 1; i <= report.repeat; ++i) {
            const name = item.tag + '-' + i;
            const outputDir = path.join(output, name);
            const result = report.runs.find(r => r.name === name);
            assert.equal(result.tag, item.tag);
            const raw = JSON.parse(pinned(path.join(outputDir, 'raw.json'), result.sha256));
            const stats = verifyRun(item, outputDir, raw, PNG, report.startupOnly);
            assert.deepEqual(result.stats, stats);
            const profile = raw.flags.find(x => x.startsWith('--user-data-dir='));
            assert(!profiles.has(profile), 'Chrome profile reused');
            profiles.add(profile);
            rows.push({ tag: item.tag, stats });
        }
    }
    for (const item of cases) {
        const first = rows.filter(row => row.tag === item.tag).map(row => row.stats[0]);
        assert.deepEqual(report.packages[item.tag], packageStats(item, first));
    }
    assert.deepEqual(report.startup, startupStats(report.runs));
    return rows;
}

module.exports = { sha, read, write, absolute, mime, pinned, openCase, args, parseEvent, sequence,
                   distribution, startupStats, packageStats, verifyRun, verify, frames, network, scenario, checkImage, halfOpacity };

if (require.main === module) {
    const options = args(false);
    const rows = verify(options, options.sha256);
    const scope = options['variant-half'] ? 'half-opacity diagnostic' : 'default opacity';
    const mode = options['startup-only'] ? 'startup only' : 'full interaction';
    console.log('Verified %d Chrome runs (%d desktop deployments, %s, %s)', rows.length, options.cases.length, scope, mode);
}
