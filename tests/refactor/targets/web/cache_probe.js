"use strict";

const pin = location.hash.slice(1);
const sw = navigator.serviceWorker;

async function report(data) {
    const response = await fetch(location.pathname, {
        method: "POST", cache: "no-store", body: JSON.stringify(data)
    });
    if (!response.ok) throw new Error("receipt refused");
    return response.json();
}

async function hash(response) {
    if (!response) return null;
    const digest = await crypto.subtle.digest("SHA-256", await response.arrayBuffer());
    return Array.from(new Uint8Array(digest), b => b.toString(16).padStart(2, "0")).join("");
}

async function main() {
    if (sw.controller || (await caches.keys()).length) throw new Error("used origin");
    const worker = "/worker.js?pin=" + pin;
    await sw.register(worker);
    await sw.ready;
    if (!sw.controller) await new Promise(resolve => sw.addEventListener("controllerchange", resolve, {once:true}));
    const controller = sw.controller;
    if (controller.scriptURL !== location.origin + worker) throw new Error("wrong controller");

    const cache = await caches.open("nova-" + pin);
    const keys = (await cache.keys()).map(key => new URL(key.url).pathname).sort();
    let step = await report({event:"ready", ua:navigator.userAgent, worker, keys});
    while (step) {
        const {file, edit, read} = step;
        const before = await hash(await cache.match(file));
        if (edit === "delete" && !await cache.delete(file)) throw new Error("item missing before deletion");
        if (edit === "corrupt") await cache.put(file, new Response("damaged"));
        const prior = await hash(await cache.match(file));
        let result;
        try {
            const response = await fetch(read, {cache:"no-store"});
            result = {status:response.status, sha:await hash(response)};
        } catch (error) {
            result = {error:error.name};
        }
        if (controller !== sw.controller) throw new Error("controller changed");
        step = await report({event:"read", ...step, before, prior, result, after:await hash(await cache.match(file))});
    }
}
main().catch(error => report({event:"error", message:String(error)}));
