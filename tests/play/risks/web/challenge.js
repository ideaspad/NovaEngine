"use strict";
// This controller is served under /control/, outside the immutable site.
// The same window never starts two managed instances.
const [token, pin] = location.hash.slice(1).split(".");
const channel = "/control/" + token;
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const sw = navigator.serviceWorker;
const state = row => ({
    generation: row?.generation ?? 0, attempt: row?.attempt ?? null,
    pending: row?.pending?.id ?? null, current: row?.current?.id ?? null,
    previous: row?.previous?.id ?? null, quarantined: row?.quarantined ?? []
});

async function report(event, data = {}) {
    const response = await fetch(channel, {
        method: "POST", body: JSON.stringify({event, ...data}), cache: "no-store"
    });
    if (!response.ok) throw Error("report refused");
}

async function readback() {
    const request = indexedDB.open("nova-activation", 1);
    const db = await new Promise((resolve, reject) => {
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
    });
    try {
        const tx = db.transaction("launch");
        const store = tx.objectStore("launch");
        const record = store.get("state"), permit = store.get("permit");
        await new Promise((resolve, reject) => {
            tx.oncomplete = resolve;
            tx.onabort = () => reject(tx.error);
        });
        return {...state(record.result), permit: permit.result != null};
    } finally {
        db.close();
    }
}

// Abort real transactions, never change the returned selection or health.
function observe(mode) {
    const proto = IDBObjectStore.prototype;
    const put = proto.put, get = proto.get, remove = proto.delete;
    let abortRead = false, armed = true, stopRevocation = ["retain", "revoke"].includes(mode);
    globalThis.operations = [];
    proto.put = function(value, key) {
        const req = put.call(this, value, key);
        if (this.name !== "launch" || key !== "state") return req;
        const tx = this.transaction;
        const entry = {put: state(value)};
        operations.push(entry);
        tx.addEventListener("complete", () => entry.outcome = "complete");
        tx.addEventListener("abort", () => {
            entry.outcome = "abort";
            entry.error = tx.error?.name ?? null;
        });
        const attempt = value.attempt && ["unknown", "abort", "retain"].includes(mode);
        const quarantine = !value.pending && mode === "isolation";
        req.addEventListener("success", () => {
            entry.success = true;
            if (armed && (attempt || quarantine)) {
                armed = false;
                abortRead = mode === "unknown";
                tx.abort();
            }
        });
        return req;
    };
    proto.get = function(key) {
        const req = get.call(this, key);
        if (this.name === "launch" && key === "state" && abortRead) {
            abortRead = false;
            const tx = this.transaction;
            const entry = {read: true};
            operations.push(entry);
            tx.addEventListener("abort", () => entry.outcome = "abort");
            req.addEventListener("success", () => tx.abort());
        }
        return req;
    };
    proto.delete = function(key) {
        const req = remove.call(this, key);
        if (stopRevocation && this.name === "launch" && key === "permit") {
            stopRevocation = false;
            const tx = this.transaction;
            const entry = {remove: key};
            operations.push(entry);
            tx.addEventListener("abort", () => {
                entry.outcome = "abort";
                entry.error = tx.error?.name ?? null;
            });
            req.addEventListener("success", () => {
                entry.success = true;
                tx.abort();
            });
        }
        return req;
    };
}

async function managed(runtime) {
    return (await runtime.getAssemblyExports(runtime.getConfig().mainAssemblyName)).WebProbe.App;
}

async function instance() {
    const {dotnet} = await import("/_framework/dotnet.js");
    const runtime = await dotnet.create();
    if (await runtime.runMain(runtime.getConfig().mainAssemblyName, []) !== 0) throw Error("runtime");
    return managed(runtime);
}

async function refuse(action) {
    try { await action(); } catch (error) { return String(error.message); }
    throw Error("expected refusal");
}

async function child() {
    const mode = opener.mode;
    observe(mode);
    if (mode === "no_query") {
        // Restrict this fresh context only. A real browser without query()
        // must not be inferred from this API-availability injection.
        Object.defineProperty(navigator.locks, "query", {value: undefined});
        if (navigator.locks.query || typeof navigator.locks.request !== "function")
            throw Error("cannot isolate query");
    }
    if (["hold", "confirm", "pending"].includes(mode)) {
        // Only this child has the selecting store and the corresponding runtime.
        const {openStore} = await import("/store.js");
        const app = await instance();
        const store = await openStore(app);
        const choice = await store.select();
        const {id, generation, attempt, reason, meta} = choice;
        app.Start(...choice.images);
        const start = performance.now();
        const result = JSON.parse(app.Frame(choice.content));
        result.frameMs = performance.now() - start;
        const health = {id, generation, attempt, frame: result.frame};
        const receipt = {id, generation, attempt, reason, version: meta.version,
            site: pin, host: meta.host, result};
        addEventListener("message", async event => {
            if (event.origin !== location.origin || event.source !== opener || event.data !== "confirm") return;
            try {
                const confirmation = await store.confirm(health);
                opener.postMessage({confirmation}, location.origin);
            } catch (error) {
                opener.postMessage({rejection: error.message}, location.origin);
            }
        }, {once: true});
        opener.postMessage(receipt, location.origin);
        return;
    }
    // Retain boot.js's original error report on the wire. Query the actual
    // managed host only after it has reported a rejected launch.
    if (["unknown", "missing", "wrong", "revoke"].includes(mode)) {
        const send = globalThis.fetch;
        globalThis.fetch = async (...args) => {
            const response = await send(...args);
            if (args[0] === channel && args[1]?.method === "POST") {
                let probe;
                try { probe = (await managed(getDotnetRuntime(0))).Frame("[9,10,11,12]"); }
                catch (error) { probe = String(error); }
                opener.postMessage({probe}, location.origin);
            }
            return response;
        };
    }
    await import("/boot.js");
}

function receive(tab) {
    return new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(Error("no reply " + globalThis.mode)), 60000);
        function accept(event) {
            if (event.origin !== location.origin || event.source !== tab || !event.isTrusted) return;
            clearTimeout(timer);
            removeEventListener("message", accept);
            resolve(event.data);
        }
        addEventListener("message", accept);
    });
}

async function launch(label, hold = false) {
    globalThis.mode = label;
    const before = await readback();
    const tab = open(location.href + ".rival", "_blank");
    if (!tab) throw Error("no test tab");
    const receipt = await receive(tab);
    const writes = structuredClone(tab.operations);
    const after = await readback();
    await report(label, {before, receipt, writes, after});
    if (!hold) tab.close();
    return {tab, receipt};
}

async function main() {
    if (sw.controller || (await caches.keys()).length) throw Error("not a new profile");
    const worker = "/worker.js?pin=" + pin;
    await sw.register(worker);
    await sw.ready;
    if (!sw.controller) await new Promise(resolve => sw.addEventListener("controllerchange", resolve, {once: true}));
    if (sw.controller.scriptURL !== location.origin + worker) throw Error("wrong worker");
    const {download, openStore, hash} = await import("/store.js");
    const api = await openStore(await instance());
    const cache = await caches.open("nova-" + pin);
    const score = "/scores.json";
    const digest = async () => {
        const response = await cache.match(score);
        return response ? hash(await response.arrayBuffer()) : null;
    };
    await report("ready", {worker, browser: navigator.userAgent, platform: navigator.platform, score: await digest()});
    await launch("first");
    async function stage(name) {
        const packet = await download("packages/" + name);
        const staged = await api.stage(packet);
        await report("stage", {name, staged, after: await readback()});
    }
    await stage("B");
    await launch("no_query");
    await launch("unknown");
    await launch("abort");
    await launch("quarantined");

    async function compete(name, label, rival) {
        await stage(name);
        const {tab, receipt} = await launch(label, true);
        const {id, generation, attempt} = receipt;
        const rejection = await refuse(() => api.confirm({id, generation, attempt, frame: receipt.result.frame}));
        await report("foreign", {name, rejection, after: await readback()});
        if (rival) await launch(rival);
        const pending = receive(tab);
        tab.postMessage("confirm", location.origin);
        const result = await pending;
        tab.close();
        await report("owner", {name, result, after: await readback()});
        if (rival) await launch("recovered");
    }
    await compete("B2", "hold", "isolation");
    await compete("B3", "confirm");
    await stage("B4");
    await launch("retain");
    await compete("B5", "pending", "revoke");
    if (!await cache.delete(score)) throw Error("no cached score");
    for (const label of ["missing", "wrong", "repair"]) {
        await report("source", {label, before: await digest()});
        await launch(label);
        await report("cached", {label, after: await digest()});
    }
    // Full navigation into the unmodified RFPORT offline phase. The issuer
    // and HTTP listener both stay outside this browser context.
    await report("disconnect");
    await delay(2500);
    sessionStorage.phase = "offline";
    location.replace("/index.html#" + token + "." + pin);
}

(opener ? child() : main()).catch(error => report("failure", {message: String(error.stack || error)}));
