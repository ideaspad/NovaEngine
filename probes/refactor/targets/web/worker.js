// The client gets a fresh loopback origin and a pinned immutable site. Business
// deliveries and test coordination stay outside this service worker cache.
const pin = new URL(location.href).searchParams.get("pin");
const name = "nova-" + pin;
const hex = bytes => Array.from(new Uint8Array(bytes), b => b.toString(16).padStart(2, "0")).join("");

async function read(response, expected) {
    if (!response || response.status !== 200) throw new Error("missing host file");
    const data = await response.clone().arrayBuffer();
    if (hex(await crypto.subtle.digest("SHA-256", data)) !== expected)
        throw new Error("host digest mismatch");
    return response;
}

async function download(path, expected) {
    const response = await fetch(path, {cache: "no-store", mode: "same-origin", redirect: "error"});
    return read(response, expected);
}

self.addEventListener("install", event => event.waitUntil((async () => {
    const cache = await caches.open(name);
    const index = await download("/files.json", pin);
    const files = await index.clone().json();
    const queue = Object.entries(files);
    async function populate() {
        while (queue.length) {
            const [path, hash] = queue.pop();
            await cache.put("/" + path, await download("/" + path, hash));
        }
    }
    await Promise.all(Array.from({length: 6}, populate));
    await cache.put("/files.json", index);
    await self.skipWaiting();
})()));

self.addEventListener("activate", event => event.waitUntil(self.clients.claim()));

async function cached(cache, path, expected) {
    try {
        return await read(await cache.match(path), expected);
    } catch {
        // Repair only the pinned version. Never serve an uncommitted download.
        await cache.put(path, await download(path, expected));
        return read(await cache.match(path), expected);
    }
}

async function serve(path) {
    const cache = await caches.open(name);
    // Check the index again after eviction or a failed request in this worker.
    const index = await cached(cache, "/files.json", pin);
    if (path === "/files.json") return index;
    const files = await index.json();
    const key = path.slice(1);
    if (!Object.hasOwn(files, key)) return new Response(null, {status: 404});
    return cached(cache, path, files[key]);
}

self.addEventListener("fetch", event => {
    const url = new URL(event.request.url);
    if (event.request.method !== "GET" || url.origin !== location.origin ||
        url.pathname.startsWith("/control/") || url.pathname.startsWith("/packages/")) return;
    event.respondWith(serve(url.pathname));
});
