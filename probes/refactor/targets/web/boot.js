import {bytes, check, download, hash, openStore} from "./store.js";

const [token, pin, role] = location.hash.slice(1).split(".");
const phase = role || sessionStorage.phase || "start";
const status = document.getElementById("status");
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));
const control = "/control/" + token;
const probes = [];
const gesture = location.search === "?gesture";
const activation = {mode: gesture ? "gesture" : "automatic"};

async function send(event, data) {
    const response = await fetch(control, {
        method: "POST", body: JSON.stringify({event, phase, ...data}), cache: "no-store"
    });
    check(response.ok, "receipt channel");
}

async function siteAvailable() {
    // This URL is explicitly excluded from the service worker's cache.
    try {
        const response = await fetch(control + "?probe=" + crypto.randomUUID(), {
            cache: "no-store", signal: AbortSignal.timeout(2000)
        });
        check(response.ok, "probe status");
        return true;
    } catch (error) {
        // Some browser/network combinations retry refused connections for
        // longer than the entire outage. The harness separately checks that
        // the listener was closed for this whole navigation and frame.
        if (error instanceof TypeError || error.name === "TimeoutError") {
            probes.push({wallMs: Date.now(), failure: error.name});
            return false;
        }
        throw error;
    }
}

async function reconnect() {
    for (let i = 0; i < 60; ++i) {
        if (await siteAvailable()) return;
        await wait(500);
    }
    throw new Error("site did not return");
}

async function refused(action) {
    try { await action(); } catch (error) { return error?.message ?? String(error); }
    throw new Error("fault accepted");
}

function reload(next) {
    sessionStorage.phase = next;
    location.reload();
}

async function coldStart() {
    const started = performance.now();
    const {dotnet} = await import("./_framework/dotnet.js");
    const runtime = await dotnet.create();
    const assembly = runtime.getConfig().mainAssemblyName;
    check(await runtime.runMain(assembly, []) === 0, "browser runtime");
    const app = (await runtime.getAssemblyExports(assembly)).WebProbe.App;
    const store = await openStore(app);
    const selected = await store.select();
    const {id, generation, attempt, reason, meta, fault} = selected;
    app.Start(...selected.images);
    function step() {
        const started = performance.now();
        const result = JSON.parse(app.Frame(selected.content));
        check(result.module === meta.module && result.dependency === meta.eligibility, "loaded bytes");
        return {...result, frameMs: performance.now() - started};
    }
    await new Promise(requestAnimationFrame);
    const result = step();
    const health = {id, generation, attempt, frame: result.frame};
    const receipt = {id, generation, attempt, reason, fault, version: meta.version, result,
        host: meta.host, site: pin, startMs: performance.now() - started, wallMs: Date.now(),
        navigationMs: performance.timeOrigin,
        heap: runtime.localHeapViewU8().byteLength,
        transfer: performance.getEntriesByType("resource").reduce((n, item) => n + item.transferSize, 0)};
    return {store, step, health, receipt};
}

function otherTab() {
    return new Promise((resolve, reject) => {
        const target = location.href + ".rival";
        activation.openMs = Date.now();
        const child = window.open(target, "_blank");
        activation.accepted = Boolean(child);
        if (!child) return reject(new Error("second tab blocked"));
        const timer = setTimeout(() => {
            window.removeEventListener("message", receive);
            child.close();
            reject(new Error("second tab timeout"));
        }, 60000);
        function receive(event) {
            if (event.origin !== location.origin || event.source !== child) return;
            window.removeEventListener("message", receive);
            clearTimeout(timer);
            activation.origin = event.origin;
            activation.receivedMs = Date.now();
            activation.matched = event.isTrusted && child.location.href === target && child.opener === window;
            child.close();
            if (!activation.matched) return reject(new Error("wrong rival"));
            resolve(event.data);
        }
        window.addEventListener("message", receive);
    });
}

async function askToOpen(receipt) {
    check(receipt.version === "B3" && receipt.generation === 8 && receipt.result.frame === 1, "B3 not ready");
    const button = document.createElement("button");
    button.id = "open-rival";
    button.disabled = true;
    button.textContent = "Open a second window to check the unconfirmed update";
    button.style.cssText = "padding:14px;font:inherit;cursor:pointer";
    status.before(button);
    // Allow a paint of the B3 receipt before asking the operator or test driver.
    await new Promise(requestAnimationFrame);
    await new Promise(requestAnimationFrame);
    activation.readyMs = Date.now();
    const pending = new Promise((resolve, reject) => {
        const timeout = setTimeout(() => {
            button.disabled = true;
            reject(new Error("activation timeout"));
        }, 60000);
        button.addEventListener("click", event => {
            clearTimeout(timeout);
            button.disabled = true;
            Object.assign(activation, {clickMs: Date.now(), trusted: event.isTrusted,
                active: navigator.userActivation?.isActive === true, visible: !document.hidden});
            if (!activation.trusted || !activation.active || !activation.visible)
                return reject(new Error("untrusted or inactive click"));
            // Stay in the trusted input callback until window.open has returned.
            otherTab().then(resolve, reject);
        }, {once: true});
        button.disabled = false;
    });
    await send("ready", {receipt, readyMs: activation.readyMs});
    return pending;
}

async function main() {
    check(/^[0-9a-f]{32}$/.test(token) && /^[0-9a-f]{64}$/.test(pin), "launch identity");
    status.textContent = "Starting " + phase + "…";
    const worker = navigator.serviceWorker;
    if (!worker.controller) {
        check(phase === "start", "lost service worker");
        await worker.register("./worker.js?pin=" + pin);
        await worker.ready;
        return reload("start");
    }
    check(new URL(worker.controller.scriptURL).searchParams.get("pin") === pin, "wrong cache");
    const offline = phase === "offline";
    if (offline) check(!(await siteAvailable()), "site up before offline boot");
    const {store, step, health, receipt} = await coldStart();
    status.textContent = phase + " · " + receipt.version + "\n" + JSON.stringify(receipt.result, null, 2);
    if (role === "rival") {
        check(window.opener && window.opener.location.href + ".rival" === location.href, "wrong opener");
        window.opener.postMessage(receipt, location.origin);
        return;
    }
    if (phase === "start") {
        // The signing process only begins compiling B when this first frame arrives.
        await send("first", {receipt, browser: navigator.userAgent, platform: navigator.platform});
        const candidate = await download("packages/B");
        const bad = structuredClone(candidate);
        bad.signature[0] ^= 1;
        const faults = {
            signature: await refused(() => store.stage(bad)),
            missing: await refused(() => store.stage({...candidate, helper: null})),
            binding: await refused(async () => store.stage(await download("packages/Wrong")))
        };
        const stage = await store.stage(candidate);
        const second = step();
        const old = await bytes("packages/old.dll");
        await store.replaceHelper("pending", old);
        await send("mixed", {stage, second, faults, old: await hash(old)});
        return reload("mixed");
    }
    if (phase === "mixed") {
        const blocked = await refused(async () => store.stage(await download("packages/B")));
        const stage = await store.stage(await download("packages/B2"));
        await send("retry", {receipt, blocked, stage});
        return reload("valid");
    }
    if (phase === "valid") {
        const confirmed = await store.confirm(health);
        await send("disconnect", {receipt, confirmed});
        // The parent closes the listener. A full navigation keeps only persistent
        // browser data and the test sequence number, never a managed instance.
        await wait(2000);
        check(!(await siteAvailable()), "site did not stop");
        return reload("offline");
    }
    if (offline) {
        check(!(await siteAvailable()), "site up during offline boot");
        const offlineEnd = Date.now();
        const failures = probes.slice();
        await reconnect();
        await store.replaceHelper("current", null);
        await send("offline", {receipt, offlineEnd, failures});
        return reload("lost");
    }
    if (phase === "lost") {
        const stage = await store.stage(await download("packages/B3"));
        await send("lost", {receipt, stage});
        return reload("late");
    }
    if (phase === "late") {
        const rival = gesture ? await askToOpen(receipt) : await otherTab();
        const rejection = await refused(() => store.confirm(health));
        activation.rejectedMs = Date.now();
        await send("late", {receipt, rival, rejection, activation});
        return reload("recovered");
    }
    if (phase === "recovered") {
        const stage = await store.stage(await download("packages/B4"));
        await send("recovered", {receipt, stage});
        return reload("last");
    }
    check(phase === "last", "unknown phase");
    const confirmed = await store.confirm(health);
    await send("complete", {receipt, confirmed});
}

main().catch(async error => {
    const failedAt = Date.now();
    status.textContent = String(error?.stack || error);
    if (phase === "offline" || phase === "valid") await reconnect();
    await send("error", {error: status.textContent, fault: error?.fault, failedAt, probes, activation});
});
