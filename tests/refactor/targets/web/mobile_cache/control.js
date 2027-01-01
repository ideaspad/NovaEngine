// Served only on /control/cache. Each trial starts in a new top-level document.
// The server supplies one trial and never injects code into the pinned site.
const [token, pin] = location.hash.slice(1).split(".");
const sw = navigator.serviceWorker;
const worker = "/worker.js?pin=" + pin;

async function report(event, data = {}) {
    const reply = await fetch("/control/" + token, {
        method: "POST", cache: "no-store", body: JSON.stringify({event, ...data})
    });
    if (!reply.ok) throw Error("invalid receipt");
}

async function digest(response) {
    if (!response) return null;
    const bytes = await crypto.subtle.digest("SHA-256", await response.arrayBuffer());
    return Array.from(new Uint8Array(bytes), b => b.toString(16).padStart(2, "0")).join("");
}

async function launch() {
    const started = performance.now();
    let app, at = "module";
    try {
        const {openStore, download} = await import("/store.js");
        at = "runtime";
        const {dotnet} = await import("/_framework/dotnet.js");
        const runtime = await dotnet.create();
        const name = runtime.getConfig().mainAssemblyName;
        if (await runtime.runMain(name, []) !== 0) throw Error("WebProbe");
        app = (await runtime.getAssemblyExports(name)).WebProbe.App;
        at = "host";
        const store = await openStore(app);
        at = "business";
        const selected = await store.select();
        const {id, generation, attempt, reason, fault, meta} = selected;
        app.Start(...selected.images);
        await new Promise(requestAnimationFrame);
        const start = performance.now();
        const result = JSON.parse(app.Frame(selected.content));
        result.frameMs = performance.now() - start;
        const receipt = {id, generation, attempt, reason, fault, version: meta.version,
            host: meta.host, site: pin, result, startMs: performance.now() - started,
            navigationMs: performance.timeOrigin, wallMs: Date.now(),
            heap: runtime.localHeapViewU8().byteLength,
            transfer: performance.getEntriesByType("resource").reduce((n, e) => n + e.transferSize, 0)};
        if (!trial) {
            await report("first", {receipt});
            const staged = await store.stage(await download("packages/B2"));
            await report("stage", {staged});
            return;
        }
        const confirmed = attempt ? await store.confirm({id, generation, attempt, frame: result.frame}) : null;
        return {receipt, confirmed};
    } catch (error) {
        if (!trial || !(error instanceof TypeError) || !["host", "module"].includes(at)) throw error;
        // A missing index stops even the module import. A missing score is
        // later, so ask the actual runtime whether a business image started.
        let probe = null;
        if (at === "host") {
            try { probe = app.Frame("[9,10,11,12]"); }
            catch (failure) { probe = String(failure); }
        } else if (globalThis.getDotnetRuntime) throw Error("runtime already loaded");
        return {blocked: {at, error: error.name, probe}};
    }
}

async function main() {
    if (!trial) {
        if (sw.controller || (await sw.getRegistrations()).length || (await caches.keys()).length)
            throw Error("origin in use");
        await sw.register(worker);
        await sw.ready;
        if (!sw.controller) await new Promise(resolve =>
            sw.addEventListener("controllerchange", resolve, {once: true}));
    }
    const controller = sw.controller;
    if (controller?.scriptURL !== location.origin + worker) throw Error("wrong worker");
    const cache = await caches.open("nova-" + pin);
    if (!trial) {
        const keys = (await cache.keys()).map(entry => new URL(entry.url).pathname).sort();
        await report("ready", {ua: navigator.userAgent, platform: navigator.platform, worker, keys});
        await launch();
        return location.reload();
    }
    const {file, edit, read} = trial.step;
    const cached = async () => digest(await cache.match(file));
    const before = await cached();
    if (edit === "delete" && !await cache.delete(file)) throw Error("missing before deletion");
    if (edit === "corrupt") await cache.put(file, new Response("damaged"));
    const prior = await cached();
    const outcome = await launch();
    const launched = await cached();
    await report("trial", {trial, navigationMs: performance.timeOrigin, before, prior, outcome, launched});
    // A read issued *after* launch cannot silently repair a broken launch.
    let result;
    try {
        const response = await fetch(read, {cache: "no-store"});
        result = {status: response.status, sha: await digest(response)};
    } catch (error) { result = {error: error.name}; }
    if (controller !== sw.controller) throw Error("changed controller");
    await report("read", {index: trial.index, result, after: await cached()});
    if (!trial.last) return location.reload();
    await new Promise(resolve => setTimeout(resolve, 2500));
    sessionStorage.phase = "offline";
    location.replace("/index.html#" + token + "." + pin);
}

main().catch(error => report("failure", {detail: String(error.stack || error).slice(0, 800)}));
