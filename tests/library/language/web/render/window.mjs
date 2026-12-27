/** One isolated headed Chrome. Only serve preverified bytes on the requested loopback port. */
import { createHash } from "node:crypto";
import { readFileSync, writeFileSync } from "node:fs";
import { createServer } from "node:http";
import { createRequire } from "node:module";
import path from "node:path";

const require = createRequire(import.meta.url);
const sha = bytes => createHash("sha256").update(bytes).digest("hex");
const plan = JSON.parse(readFileSync("plan.json", "utf8"));
const { chromium } = require(plan.playwright);
const origin = "http://127.0.0.1:" + plan.port;
const prefix = "/" + plan.run + "/";
if (!["native", "managed"].includes(plan.mode)) throw Error("bad mode");
const entry = prefix + "index.html?game=" + plan.mode;
const url = origin + entry;
const report = {
    run: plan.run, receipt: plan.receipt, manifest: plan.manifest, url,
    playwright: require(path.join(plan.playwright, "package.json")).version,
    traffic: [], responses: [], console: [], errors: [], lifecycle: []
};
const event = name => report.lifecycle.push({name, at: Date.now()});
const files = new Map();
for (const [name, hash] of Object.entries(plan.files)) {
    if (!/^(?:(?:_framework|pack)\/)?[a-zA-Z0-9_.-]+\.(?:html|js|mjs|json|pack|wasm)$/.test(name)) throw Error("bad asset name");
    const data = readFileSync(path.join(plan.site, name));
    if (sha(data) !== hash) throw Error("asset changed: " + name);
    files.set(prefix + name, data);
}
const mime = {".mjs": "text/javascript", ".json": "application/json", ".pack": "application/octet-stream",
              ".html": "text/html", ".js": "text/javascript", ".wasm": "application/wasm"};
const server = createServer((req, res) => {
    const valid = req.method === "GET" && req.headers.host === "127.0.0.1:" + plan.port;
    const asset = req.url === entry ? prefix + "index.html" : req.url;
    const data = valid && files.get(asset);
    const icon = valid && req.url === "/favicon.ico";
    const code = data ? 200 : icon ? 204 : 404;
    if (!data && !icon) report.errors.push("unexpected GET " + req.url);
    // The entry URL has a game selector. Resolve its type from the verified asset.
    const contentType = mime[path.extname(asset)] ?? "text/plain";
    report.traffic.push({path: asset, status: code, bytes: data?.length ?? 0, sha256: data ? sha(data) : null,
                         contentType});
    res.writeHead(code, {"Cache-Control": "no-store", "Content-Length": data?.length ?? 0,
        "Content-Type": contentType});
    res.end(data || undefined);
});
let browser, context, page;
const pending = [];
let end, timer;
const completed = new Promise(resolve => { end = resolve; });
function fail(error) {
    report.errors.push(String(error?.stack || error));
    end(false);
}
try {
    await new Promise((resolve, reject) => {
        server.once("error", reject);
        server.listen(plan.port, "127.0.0.1", resolve);
    });
    event("listening");
    browser = await chromium.launch({
        headless: false, chromiumSandbox: true, executablePath: plan.chrome, timeout: 45000,
        ignoreDefaultArgs: ["--enable-unsafe-swiftshader"],
        args: ["--window-size=640,480", "--disable-software-rasterizer", "--disable-background-networking", "--no-first-run"]
    });
    event("launched");
    report.version = browser.version();
    browser.on("disconnected", () => event("disconnected"));
    context = await browser.newContext({serviceWorkers: "block", acceptDownloads: false});
    context.on("close", () => event("context-closed"));
    page = await context.newPage();
    page.on("close", () => event("page-closed"));
    page.on("pageerror", fail);
    page.on("crash", () => fail("page crashed"));
    page.on("popup", () => fail("unexpected popup"));
    page.on("requestfailed", req => fail(req.url() + ": " + req.failure()?.errorText));
    page.on("console", message => {
        const row = {type: message.type(), text: message.text(), source: message.location().url,
                     time: message.timestamp()};
        report.console.push(row);
        if (row.type === "error" || row.type === "warning") fail(row.text);
        if (row.text === "NovaHaloRender OK") end(true);
    });
    await context.route("**/*", async route => {
        const req = route.request(), address = new URL(req.url());
        if (req.method() === "GET" && address.origin === origin && (!address.search || req.url() === url) &&
            (files.has(address.pathname) || address.pathname === "/favicon.ico")) {
            await route.continue();
        } else {
            fail("unexpected request " + req.url());
            await route.abort();
        }
    });
    page.on("response", response => {
        pending.push((async () => {
            const address = new URL(response.url());
            if (address.pathname === "/favicon.ico" && response.status() === 204) return;
            const contentType = await response.headerValue("content-type");
            if (contentType !== mime[path.extname(address.pathname)]) {
                fail("unexpected content type for " + address.pathname + ": " + contentType);
            }
            const data = await response.body();
            report.responses.push({path: address.pathname, status: response.status(),
                                   bytes: data.length, sha256: sha(data), contentType});
        })().catch(fail));
    });
    timer = setTimeout(() => fail("completion deadline"), 45000);
    event("navigation");
    await page.goto(url, {waitUntil: "load", timeout: 45000});
    if (!await completed) throw Error("no successful end marker");
    clearTimeout(timer);
    event("marker");
    // Observe two further native frames to catch errors after the last result.
    // No console hooks, frame replacements or init scripts are injected into the game.
    report.tail = await Promise.race([
        page.evaluate(async () => {
            const frames = [await new Promise(requestAnimationFrame), await new Promise(requestAnimationFrame)];
            return {frames, surfaceIntact: globalThis.novaSurfaceIntact(), witness: globalThis.novaRender, href: location.href, userAgent: navigator.userAgent, ready: document.readyState,
                    visible: document.visibilityState, secure: isSecureContext};
        }),
        new Promise((_, reject) => {
            timer = setTimeout(() => reject(Error("animation frames timed out")), 15000);
        })
    ]);
    clearTimeout(timer);
    await Promise.all(pending);
    if ((await page.pageErrors()).length) fail("page reported unhandled errors");
    event("tail");
} catch (error) {
    fail(error);
} finally {
    clearTimeout(timer);
    if (page) await page.close().catch(fail);
    if (context) await context.close().catch(fail);
    if (browser) await browser.close().catch(fail);
    if (server.listening) {
        await new Promise(resolve => {
            server.close(resolve);
            server.closeAllConnections();
        });
        event("server-closed");
    }
    await Promise.all(pending);
    writeFileSync("observed.json", JSON.stringify(report, null, 2) + "\n");
    if (report.errors.length) process.exitCode = 1;
}
