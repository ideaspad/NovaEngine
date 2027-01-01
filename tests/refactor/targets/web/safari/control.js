"use strict";
// This page is outside the signed application. It runs only before navigation
// and after B4. The installed worker already excludes /control/ from its cache.
async function measure() {
    const status = document.getElementById("status");
    const start = location.pathname.endsWith("/start");
    const base = location.pathname.replace(/\/(start|finish)$/, "");
    const worker = navigator.serviceWorker;
    const controller = worker?.controller;
    const description = {
        agent: navigator.userAgent,
        platform: navigator.platform,
        secure: isSecureContext,
        controlledBy: controller ? new URL(controller.scriptURL).searchParams.get("pin") : null,
        locks: typeof navigator.locks?.request === "function" && typeof navigator.locks?.query === "function",
        storage: typeof indexedDB !== "undefined" && typeof caches !== "undefined",
        crypto: Boolean(globalThis.crypto?.subtle && globalThis.crypto?.randomUUID),
        cacheCount: globalThis.caches ? (await caches.keys()).length : null,
        databases: globalThis.indexedDB?.databases ? (await indexedDB.databases()).length : null,
        workers: worker?.getRegistrations ? (await worker.getRegistrations()).length : null
    };
    async function send(record) {
        const response = await fetch(base + "/sample", {
            method: "POST", cache: "no-store", credentials: "omit", redirect: "error",
            headers: {"Content-Type": "application/json"}, body: JSON.stringify(record)
        });
        if (!response.ok) throw new Error("Observation refused");
        return response.json();
    }
    let next = await send({step: start ? "before" : "after", description});
    for (let i = 0; i !== 3; ++i) {
        if (typeof next.challenge !== "string") throw new Error("Missing clock challenge");
        next = await send({challenge: next.challenge, wallMs: Date.now()});
    }
    if (start) {
        const url = new URL(next.launch, location.origin);
        if (url.origin !== location.origin || url.pathname !== "/index.html" || url.search !== "?gesture")
            throw new Error("Unexpected application URL");
        location.replace(url.href);
    } else {
        status.textContent = "Clock checks complete. Return to the test Mac and close only the test tabs.";
    }
}

measure().catch(() => {
    document.getElementById("status").textContent =
        "This test cannot continue. Keep the failure log on the test Mac. Do not change Safari settings.";
});
