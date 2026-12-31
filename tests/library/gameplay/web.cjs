// TEST-010-13. Observe the unmodified game in desktop Chrome.
'use strict';
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const http = require('node:http');
const {openCase, mime, absolute} = require('../platform/web/verify.cjs');

async function run() {
    const [, , folder, pin, chrome, playwright, pngjs, out] = process.argv;
    const item = openCase(folder, pin);
    assert.equal(item.receipt.language, 'managed');
    const {chromium} = require(absolute(playwright));
    const {PNG} = require(absolute(pngjs));
    const relative = path.relative(path.resolve(__dirname, '../../..'), out);
    assert(path.isAbsolute(out) && (path.isAbsolute(relative) || relative.split(path.sep)[0] === '..'));
    fs.mkdirSync(out);
    const requests = [], events = [], errors = [];
    let alternateAvailable = false;
    const server = http.createServer((req, res) => {
        const name = req.url.slice(1);
        const data = item.data.get(name);
        requests.push(name);
        if (name === 'q/startup.pack' && !alternateAvailable) {
            res.writeHead(503, {'Cache-Control': 'no-store'});
            return res.end();
        }
        res.writeHead(data ? 200 : name === 'favicon.ico' ? 204 : 404, {'Content-Type': mime(name)});
        res.end(data);
    });
    await new Promise(resolve => server.listen(0, '127.0.0.1', resolve));
    let browser;
    try {
        browser = await chromium.launch({
            executablePath: absolute(chrome), headless: false, chromiumSandbox: true,
            ignoreDefaultArgs: ['--enable-unsafe-swiftshader'],
            args: ['--disable-software-rasterizer', '--force-device-scale-factor=1', '--disable-background-networking']
        });
        const page = await browser.newPage({viewport: {width: 900, height: 600}, deviceScaleFactor: 1});
        page.setDefaultTimeout(15000);
        page.on('pageerror', e => { errors.push(e.message); console.error(e.message); });
        page.on('console', msg => {
            const text = msg.text();
            if (msg.type() === 'error') console.error(text);
            if (!text.startsWith('NOVA_WEB ')) return;
            const row = JSON.parse(text.slice(9));
            events.push(row);
            if (['startup', 'stopped', 'error', 'pointerdown', 'pointerup', 'contentUnavailable',
                 'webglcontextlost', 'webglcontextrestored'].includes(row.event))
                console.log(text);
        });
        console.log('Chrome', browser.version(), 'package', item.receipt.buildId);
        await page.goto('http://127.0.0.1:' + server.address().port + '/index.html');
        const canvas = page.locator('#canvas');
        const box = await canvas.boundingBox();
        assert.deepEqual([box.width, box.height], [640, 360]);
        async function observe(label, expected, green = false) {
            let actual;
            let color;
            for (let attempt = 0; attempt < 30; ++attempt) {
                const png = await canvas.screenshot({path: path.join(out, label + '.png')});
                const {width, height, data} = PNG.sync.read(png);
                assert.deepEqual([width, height], [640, 360]);
                actual = [];
                let inside = false;
                for (let x = 5; x < width - 5; ++x) {
                    const i = (width * 80 + x) * 4;
                    const lit = data[i] + data[i + 1] + data[i + 2] > 20;
                    if (lit !== inside) actual.push(x);
                    inside = lit;
                }
                const offset = (width * 80 + 40) * 4;
                color = [...data.subarray(offset, offset + 3)];
                if (String(actual) === String(expected) && color[green ? 1 : 0] > 0) break;
                if (errors.length || events.some(e => e.event === 'error')) break;
                await page.waitForTimeout(150);
            }
            console.log(label, actual, color);
            assert.deepEqual(actual, expected);
            assert.deepEqual(color, green ? [0, 207, 0] : [86, 0, 0]);
        }
        await observe('start', [24, 56, 234, 266]);
        await canvas.click({position: {x: 40, y: 80}});
        await observe('left', [28, 60, 234, 266]);
        await canvas.click({position: {x: 250, y: 80}});
        await observe('right', [28, 60, 238, 270]);
        assert(!requests.some(x => x.startsWith('q/') || x.includes('onDemand.pack')));
        await page.keyboard.press('Space');
        const missing = () => events.some(e => e.event === 'contentUnavailable' && e.path === 'q/startup.pack');
        for (let i = 0; i < 100 && !missing(); ++i) await page.waitForTimeout(50);
        assert(missing(), 'the server must reject the candidate at least once');
        await observe('unavailable', [28, 60, 238, 270]);
        alternateAvailable = true;
        await observe('recovered', [28, 60, 238, 270], true);
        assert(requests.filter(x => x === 'q/startup.pack').length >= 2);
        const loss = await canvas.evaluateHandle(node => node.getContext('webgl2').getExtension('WEBGL_lose_context'));
        const seen = name => events.some(e => e.event === name);
        async function waitEvent(name) {
            for (let i = 0; i < 100 && !seen(name); ++i) await page.waitForTimeout(50);
            assert(seen(name), name);
        }
        await loss.evaluate(extension => extension.loseContext());
        await waitEvent('webglcontextlost');
        await page.waitForTimeout(250);
        await loss.evaluate(extension => extension.restoreContext());
        await waitEvent('webglcontextrestored');
        await observe('rebound', [28, 60, 238, 270], true);
        await canvas.click({position: {x: 40, y: 80}});
        await observe('after-rebind', [32, 64, 238, 270], true);
        await page.keyboard.press('Space');
        await observe('restored', [32, 64, 238, 270]);
        await page.locator('#quit').click();
        await page.getByText('已退出', {exact: true}).waitFor();
        assert(events.some(e => e.event === 'stopped' && e.ok));
        assert.equal(events.filter(e => e.event === 'pointerdown').length, 3);
        assert.deepEqual(errors, []);
        console.log('PASS gameplay, deferred startup, missing candidate, retry, device restore and new input');
    } finally {
        if (browser) await browser.close();
        server.close();
    }
}
run().catch(e => { console.error(e); process.exitCode = 1; });
