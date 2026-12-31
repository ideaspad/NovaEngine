// RFPORT-04-CACHE-LOGIC. Run with Node.js. All requests and storage faults are local test doubles.
const assert = require("node:assert/strict");
const {createHash, webcrypto} = require("node:crypto");
const {readFileSync} = require("node:fs");
const {join} = require("node:path");
const vm = require("node:vm");

const worker = readFileSync(join(__dirname, "../../../../probes/refactor/targets/web/worker.js"));
const digest = data => createHash("sha256").update(data).digest("hex");
const index = "/files.json", item = "/scores.json";
function site(scores) {
    const body = JSON.stringify(scores);
    return new Map([[item, body], [index, JSON.stringify({"scores.json": digest(body)})]]);
}
const original = site([9, 10, 11, 12]);
const different = site([10]);
const pin = digest(original.get(index));
const origin = "http://127.0.0.1:12345";
const events = {}, stored = new Map(), fromCache = new WeakSet();
const requests = [], writes = [];
let fault;

const cache = {
    async match(path) {
        const response = stored.get(path)?.clone();
        if (response) fromCache.add(response);
        return response;
    },
    async put(path, response) {
        writes.push(path);
        if (fault === "writeRejected") throw new DOMException("forced", "QuotaExceededError");
        if (fault === "writeDropped") return;
        stored.set(path, fault === "readbackAltered" ? new Response(different.get(path)) : response);
    }
};

// One worker instance across failures and retries exposes a permanently rejected catalog promise.
vm.runInNewContext(worker.toString(), {
    location: new URL(origin + "/worker.js?pin=" + pin), URL, Response, crypto: webcrypto,
    self: {addEventListener(name, fn) { events[name] = fn; }},
    caches: {async open(name) {
        assert.equal(name, "nova-" + pin);
        return cache;
    }},
    async fetch(path, options) {
        requests.push({path, options: {...options}});
        if (fault === "offline") throw new TypeError("forced offline");
        if (fault === "gone") return new Response(original.get(path), {status: 503});
        if (fault === "partial") return new Response(original.get(path), {status: 206});
        return new Response((fault === "wrong" ? different : original).get(path));
    }
}, {filename: "worker.js"});

function request(path, method = "GET") {
    let result;
    events.fetch({
        request: {url: new URL(path, origin).href, method},
        respondWith(value) { result = value; }
    });
    return result;
}

async function checkCached(path) {
    const response = await request(path);
    assert.ok(fromCache.has(response), "expected a response read back from Cache Storage");
    assert.equal(response.status, 200);
    assert.equal(await response.text(), original.get(path));
}

function checkTraffic(downloads, puts) {
    assert.deepEqual(requests, downloads.map(path => ({
        path, options: {cache: "no-store", mode: "same-origin", redirect: "error"}
    })));
    assert.deepEqual(writes, puts);
    requests.length = writes.length = 0;
}

const networkFaults = ["offline", "gone", "partial", "wrong"];
const storageFaults = ["writeRejected", "writeDropped", "readbackAltered"];
async function exercise(path, damaged, mode) {
    for (const [key, data] of original) stored.set(key, new Response(data));
    if (damaged) stored.set(path, new Response("damaged"));
    else stored.delete(path);

    fault = mode;
    await assert.rejects(request(item));
    checkTraffic([path], storageFaults.includes(mode) ? [path] : []);

    fault = null;
    await checkCached(item);
    checkTraffic([path], [path]);

    fault = "offline";
    await checkCached(index);
    await checkCached(item);
    checkTraffic([], []);
}

async function main() {
    let faultCases = 0;
    for (const path of [index, item]) {
        for (const damaged of [false, true]) {
            for (const mode of [...networkFaults, ...storageFaults]) {
                try {
                    await exercise(path, damaged, mode);
                } catch (cause) {
                    throw new Error([path, damaged ? "damaged" : "missing", mode].join(" "), {cause});
                }
                faultCases++;
            }
        }
    }
    const missing = ["/unknown", "/constructor", "/__proto__"];
    const bypass = ["/control/test", "/packages/test", "http://127.0.0.1:54321/scores.json"];
    for (const path of missing) assert.equal((await request(path)).status, 404);
    for (const path of bypass) assert.equal(request(path), undefined);
    assert.equal(request(item, "POST"), undefined);
    checkTraffic([], []);
    const routeCases = missing.length + bypass.length + 1;
    assert.deepEqual([faultCases, routeCases], [28, 7]);
    console.log(JSON.stringify({mode: "node-vm-only", node: process.version, worker: digest(worker),
        syntheticSite: pin, faultCases, routeCases, result: "pass"}));
}

main().catch(error => {
    console.error(error);
    process.exitCode = 1;
});
