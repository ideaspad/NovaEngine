// Run with node --test. The IndexedDB double controls completion and abort
// ordering. Browser and managed execution are covered by separate RFPORT runs.
const assert = require("node:assert/strict");
const {createHash, generateKeyPairSync, sign} = require("node:crypto");
const {readFileSync} = require("node:fs");
const {join} = require("node:path");
const {test} = require("node:test");

const source = readFileSync(join(__dirname, "../../../../probes/refactor/targets/web/store.js"));
const modulePromise = import("data:text/javascript;base64," + source.toString("base64"));
const digest = data => createHash("sha256").update(data).digest("hex");
const {publicKey, privateKey} = generateKeyPairSync("ec", {namedCurve: "prime256v1"});
const scores = Buffer.from("[9,10,11,12]");
const contract = {target: "browser-wasm", runtime: "test", content: digest(scores)};
const key = publicKey.export({type: "spki", format: "der"}).toString("base64");
function packet(version) {
    const rule = Buffer.from("rule-" + version);
    const helper = version === "A" ? null : Buffer.from("helper-" + version);
    const fields = {...contract, version, module: digest(rule), eligibility: helper ? digest(helper) : ""};
    const manifest = Buffer.from(JSON.stringify(fields, Object.keys(fields).sort()));
    const signature = sign("sha256", manifest, {key: privateKey, dsaEncoding: "ieee-p1363"});
    return {manifest, signature, rule, helper};
}

async function fixture() {
    const {openStore} = await modulePromise;
    const baseline = packet("A");
    const files = new Map([
        ["client.json", JSON.stringify({contract, key})], ["scores.json", scores],
        ["baseline/manifest.json", baseline.manifest], ["baseline/manifest.sig", baseline.signature],
        ["baseline/Rule.dll", baseline.rule]
    ]);
    globalThis.fetch = async path => new Response(files.get(path), {status: files.has(path) ? 200 : 404});
    let locked = false;
    let tail = Promise.resolve();
    const leases = new Map();
    const locks = {async query() {
        return {held: Array.from(leases.keys(), name => ({name}))};
    }, request(name, fn, action) {
        if (action) {
            assert.equal(locked, true);
            assert.match(name, /^nova-attempt-/);
            if (fn.steal) {
                leases.get(name)?.reject(new DOMException("stolen", "AbortError"));
                leases.delete(name);
                return Promise.resolve(action({name}));
            }
            assert.equal(leases.has(name), false);
            return new Promise((resolve, reject) => {
                const lease = {reject};
                leases.set(name, lease);
                Promise.resolve(action({name})).then(() => {
                    if (leases.get(name) === lease) leases.delete(name);
                    resolve();
                }, reject);
            });
        }
        assert.equal(name, "nova-activation");
        const result = tail.then(async () => {
            assert.equal(locked, false);
            locked = true;
            try { return await fn(); } finally { locked = false; }
        });
        tail = result.catch(() => {});
        return result;
    }};
    Object.defineProperty(globalThis, "navigator", {value: {locks}, configurable: true});
    const db = {
        data: new Map(), writes: [], faults: [],
        transaction(name, mode, options) {
            assert.equal(locked, true, "all reads and recovery belong to the single writer");
            assert.equal(name, "launch");
            assert.equal(options.durability, "strict");
            const next = structuredClone(this.data);
            const read = mode === "readonly";
            let op = read ? "read" : "revoke";
            const store = {
                get: k => ({result: next.get(k)}),
                put: (v, k) => {
                    assert.equal(read, false);
                    next.set(k, structuredClone(v));
                    if (k === "state") {
                        op = "write";
                        this.writes.push(structuredClone(v));
                    }
                    return {result: k};
                },
                delete: k => { next.delete(k); return {}; }
            };
            const tx = {error: null, objectStore: () => store};
            queueMicrotask(() => {
                const fault = this.faults[0];
                if (fault?.op === op) {
                    this.faults.shift();
                    fault.after?.(this.data);
                    tx.error = fault.error ?? null;
                    tx.onabort();
                } else {
                    if (!read) this.data = next;
                    tx.oncomplete();
                }
            });
            return tx;
        }
    };
    globalThis.indexedDB = {open() {
        const request = {result: db};
        queueMicrotask(() => request.onsuccess());
        return request;
    }};
    return {
        db, files, open: () => openStore({Runtime: () => "test", Inspect() {}}),
        state: () => structuredClone(db.data.get("state"))
    };
}

const frame = ({id, generation, attempt}) => ({id, generation, attempt, frame: 1});

async function confirmVersion(open, version) {
    const app = await open();
    const {id} = await app.stage(packet(version));
    const choice = await app.select();
    assert.equal(choice.id, id);
    await app.confirm(frame(choice));
    return id;
}

test("failed readiness publishes neither a permit nor the pending combination", async () => {
    const {open, db, state} = await fixture();
    const app = await open();
    const bad = packet("B");
    bad.signature[0] ^= 1;
    await assert.rejects(app.stage(bad), /signature/);
    assert.equal(db.writes.length, 0);
    db.faults.push({op: "write"});
    await assert.rejects(app.stage(packet("B")), /ready_aborted/);
    assert.equal(state(), undefined);
    assert.equal(db.data.has("permit"), false);
    assert.equal((await app.select()).meta.version, "A");
    assert.equal((await app.stage(packet("B"))).generation, 1);
});

test("E7: a successful put followed by a null-error abort selects A now and quarantines B", async () => {
    const {open, db, state} = await fixture();
    const app = await open();
    const {id} = await app.stage(packet("B"));
    db.faults.push({op: "write"});
    const selected = await app.select();
    assert.equal(selected.meta.version, "A");
    assert.equal(selected.attempt, null);
    assert.equal(selected.reason, "attempt_aborted");
    assert.deepEqual(selected.fault, {phase: "attempt", generation: 2, id, event: "abort", error: null});
    assert.ok(db.writes[1].attempt);
    assert.equal(state().pending, null);
    assert.deepEqual(state().quarantined, [id]);
    await assert.rejects(app.stage(packet("B")), /quarantined/);
    await app.stage(packet("B2"));
    const retry = await app.select();
    assert.equal(retry.meta.version, "B2");
    assert.equal(await app.confirm(frame(retry)), 5);
});

test("a failed C attempt retains previously confirmed B and reports the storage error", async () => {
    const {open, db} = await fixture();
    const app = await open();
    await app.stage(packet("B"));
    await app.confirm(frame(await app.select()));
    await app.stage(packet("C"));
    db.faults.push({op: "write", error: new DOMException("full", "QuotaExceededError")});
    const selected = await app.select();
    assert.equal(selected.meta.version, "B");
    assert.equal(selected.fault.error, "QuotaExceededError");
    assert.equal(selected.attempt, null);
});

test("an unreadable rollback stops this launch; a clean launch resolves the pending record", async () => {
    const {open, state, db} = await fixture();
    const app = await open();
    await app.stage(packet("B"));
    const before = state();
    db.faults.push({op: "write"}, {op: "read"});
    await assert.rejects(app.select(), error => {
        assert.match(error.message, /commit_unknown/);
        assert.equal(error.fault.id, before.pending.id);
        assert.equal(error.fault.phase, "attempt");
        return true;
    });
    assert.deepEqual(state(), before);
    assert.equal(db.writes.length, 2);
    const restart = await open();
    assert.equal((await restart.select()).meta.version, "B");
});

test("changed generation, bytes or permit cannot be rewritten after an abort", async () => {
    for (const change of [
        data => ++data.get("state").generation,
        data => data.get("state").pending.packet.rule[0] ^= 1,
        data => data.delete("permit")
    ]) {
        const {open, db} = await fixture();
        const app = await open();
        await app.stage(packet("B"));
        db.faults.push({op: "write", after: change});
        await assert.rejects(app.select(), /commit_unknown/);
        assert.equal(db.writes.length, 2);
    }
});

test("only the selecting instance may confirm its own first frame", async () => {
    const {open} = await fixture();
    const parent = await open(), child = await open();
    await parent.stage(packet("B"));
    const health = frame(await child.select());
    await assert.rejects(parent.confirm(health), /stale_health/);
    for (const invalid of [{frame: 2}, {attempt: null}, {generation: 1}, {id: "0".repeat(64)}])
        await assert.rejects(child.confirm({...health, ...invalid}), /stale_health/);
    assert.equal(await child.confirm(health), 3);
    await assert.rejects(child.confirm(health), /stale_health/);
});

test("failed confirmation ends that attempt and the next launch isolates it", async () => {
    const {open, db} = await fixture();
    const app = await open();
    await app.stage(packet("B"));
    const health = frame(await app.select());
    db.faults.push({op: "write"});
    await assert.rejects(app.confirm(health), /confirm_aborted/);
    await assert.rejects(app.confirm(health), /stale_health/);
    const selected = await (await open()).select();
    assert.equal(selected.meta.version, "A");
    assert.equal(selected.reason, "unconfirmed");
});

for (const mode of ["replayed", "concurrent"]) {
    test(`a confirmation read abort invalidates a ${mode} first-frame receipt`, async () => {
        const {open, db, state} = await fixture();
        const app = await open();
        const {id} = await app.stage(packet("B"));
        const health = frame(await app.select());
        const before = structuredClone(db.data);
        db.faults.push({op: "read"});
        const first = assert.rejects(app.confirm(health), /read_aborted/);
        if (mode === "replayed") await first;
        await Promise.all([first, assert.rejects(app.confirm(health), /stale_health/)]);
        assert.deepEqual(db.data, before);
        const restart = await (await open()).select();
        assert.equal(restart.meta.version, "A");
        assert.equal(restart.reason, "unconfirmed");
        assert.deepEqual(state().quarantined, [id]);
    });
}

test("a damaged current version cannot displace a valid previous one at confirmation", async () => {
    const {open, state, files} = await fixture();
    const stable = await confirmVersion(open, "B");
    await confirmVersion(open, "B2");
    const app = await open();
    const {id} = await app.stage(packet("B3"));
    const health = frame(await app.select());
    await app.replaceHelper("current", null);
    assert.equal(await app.confirm(health), health.generation + 1);
    assert.equal(state().current.id, id);
    assert.equal(state().previous.id, stable);
    await app.replaceHelper("current", null);
    files.delete("baseline/Rule.dll");
    const restart = await (await open()).select();
    assert.equal(restart.id, stable);
    assert.equal(restart.attempt, null);
});

test("an aborted confirmation preserves the history even when current is damaged", async () => {
    const {open, db} = await fixture();
    const stable = await confirmVersion(open, "B");
    await confirmVersion(open, "B2");
    const app = await open();
    await app.stage(packet("B3"));
    const health = frame(await app.select());
    await app.replaceHelper("current", null);
    const before = structuredClone(db.data);
    db.faults.push({op: "write"});
    await assert.rejects(app.confirm(health), /confirm_aborted/);
    assert.deepEqual(db.data, before);
    await assert.rejects(app.confirm(health), /stale_health/);
    assert.equal((await (await open()).select()).id, stable);
});

async function restagePrevious(open) {
    const original = packet("B"), first = await open();
    const {id} = await first.stage(original);
    await first.confirm(frame(await first.select()));
    const current = await confirmVersion(open, "B2");
    const app = await open();
    assert.equal((await app.stage(original)).id, id);
    return {app, id, current};
}

for (const mode of ["damaged current", "quarantine abort", "later damage"]) {
    test(`an unconfirmed B cannot run from previous after restaging it: ${mode}`, async () => {
        const {open, state, db} = await fixture();
        const {app, id, current} = await restagePrevious(open);
        const health = frame(await app.select());
        assert.equal(health.id, id);
        if (mode === "later damage") assert.equal((await (await open()).select()).id, current);
        await app.replaceHelper("current", null);
        if (mode === "quarantine abort") db.faults.push({op: "write"});
        const choice = await (await open()).select();
        assert.equal(choice.meta.version, "A");
        assert.equal(choice.attempt, null);
        if (mode === "quarantine abort") assert.equal(choice.fault.phase, "quarantine");
        await assert.rejects(app.confirm(health), /stale_health/);
        assert.equal((await (await open()).select()).meta.version, "A");
        assert.ok(state().quarantined.includes(id));
    });
}

for (const damaged of [false, true]) {
    test(`a confirmed B must be unique and usable when old B is ${damaged ? "damaged" : "intact"}`, async () => {
        const {open, state} = await fixture();
        const {app, id} = await restagePrevious(open);
        const health = frame(await app.select());
        await app.replaceHelper("current", null);
        if (damaged) await app.replaceHelper("previous", null);
        await app.confirm(health);
        assert.equal(state().current.id, id);
        assert.equal(state().previous, null);
        assert.ok(!state().quarantined.includes(id));
        assert.equal((await (await open()).select()).id, id);
    });
}

test("missing query cannot start a pending B through its previous copy", async () => {
    const {open, db} = await fixture();
    const {app, id} = await restagePrevious(open);
    await app.replaceHelper("current", null);
    const before = structuredClone(db.data), query = navigator.locks.query;
    delete navigator.locks.query;
    const choice = await (await open()).select();
    assert.equal(choice.meta.version, "A");
    assert.equal(choice.reason, "lock_query_required");
    assert.deepEqual(db.data, before);
    navigator.locks.query = query;
    const next = await open();
    const pending = await next.select();
    assert.equal(pending.id, id);
    await next.confirm(frame(pending));
});

test("a legacy journal listing current in quarantine must recover the usable previous version", async () => {
    const {open, db} = await fixture();
    const stable = await confirmVersion(open, "B");
    const blocked = await confirmVersion(open, "B2");
    db.data.get("state").quarantined.push(blocked);
    assert.equal((await (await open()).select()).id, stable);
    assert.equal((await (await open()).select()).id, stable);
});

test("the installed baseline cannot be staged as its own replacement", async () => {
    const {open, db} = await fixture();
    const {download} = await modulePromise;
    const app = await open();
    await assert.rejects(app.stage(await download("baseline")), /busy/);
    assert.equal(db.data.size, 0);
    assert.equal((await app.select()).meta.version, "A");
    assert.equal(db.writes.length, 0);
});

test("a legacy unconfirmed attempt at the installed baseline cannot fall back to itself", async () => {
    const {open, db, state} = await fixture();
    const baseline = await (await modulePromise).download("baseline");
    const id = digest(baseline.manifest), permit = crypto.randomUUID();
    db.data.set("state", {generation: 2, pending: {id, packet: baseline, permit}, attempt: crypto.randomUUID(),
        current: null, previous: null, quarantined: []});
    db.data.set("permit", permit);
    await assert.rejects((await open()).select(), /quarantined/);
    assert.deepEqual(state().quarantined, [id]);
    assert.equal(db.data.has("permit"), false);
    await assert.rejects((await open()).select(), /quarantined/);
});

test("the previous holder cannot confirm even if the quarantine write failed", async () => {
    const {open, state, db} = await fixture();
    const old = await open(), rival = await open();
    await old.stage(packet("B"));
    const health = frame(await old.select());
    const before = state();
    db.faults.push({op: "write"});
    const selected = await rival.select();
    assert.equal(selected.meta.version, "A");
    assert.equal(selected.reason, "unconfirmed");
    assert.equal(selected.fault.phase, "quarantine");
    assert.deepEqual(state(), before);
    await assert.rejects(old.confirm(health), /stale_health/);
    assert.equal((await rival.select()).reason, "unconfirmed");
    assert.equal(state().pending, null);
});

test("two concurrent selectors issue at most one attempt and invalidate the loser's receipt", async () => {
    const {open, state} = await fixture();
    const first = await open(), second = await open();
    await first.stage(packet("B"));
    const [one, two] = await Promise.all([first.select(), second.select()]);
    assert.equal(one.meta.version, "B");
    assert.equal(two.meta.version, "A");
    assert.equal(two.reason, "unconfirmed");
    assert.equal(two.attempt, null);
    await assert.rejects(first.confirm(frame(one)), /stale_health/);
    assert.equal(state().generation, 3);
});

test("two failed writes never leave a granted pending combination for automatic retry", async () => {
    const {open, db, state} = await fixture();
    const app = await open();
    const {id} = await app.stage(packet("B"));
    db.faults.push({op: "write"}, {op: "write"});
    const first = await app.select();
    assert.equal(first.meta.version, "A");
    assert.equal(first.fault.phase, "attempt");
    assert.equal(first.generation, 1);
    assert.equal(state().pending.id, id);
    assert.equal(db.data.has("permit"), false);
    const second = await (await open()).select();
    assert.equal(second.meta.version, "A");
    assert.equal(second.reason, "unconfirmed");
    assert.deepEqual(state().quarantined, [id]);
    assert.equal(db.writes.filter(row => row.attempt).length, 1);
});

test("an aborted pending quarantine cannot trigger a second quarantine for damaged current", async () => {
    const {open, db, state} = await fixture();
    const stable = await confirmVersion(open, "B");
    const damaged = await confirmVersion(open, "B2");
    const app = await open();
    const {id, generation} = await app.stage(packet("B3"));
    await app.replaceHelper("current", null);
    const before = state(), writes = db.writes.length;
    db.faults.push({op: "write"}, {op: "write"});
    const choice = await app.select();
    assert.equal(choice.id, stable);
    assert.equal(choice.generation, generation);
    assert.equal(choice.attempt, null);
    assert.equal(choice.fault.phase, "attempt");
    assert.deepEqual(state(), before);
    assert.equal(db.data.has("permit"), false);
    assert.equal(db.writes.length, writes + 2);
    assert.equal((await (await open()).select()).id, stable);
    assert.deepEqual(state().quarantined, [id, damaged]);
});

test("a revoked permit and indeterminate quarantine stop the launch without another write", async () => {
    const {open, db} = await fixture();
    const first = await open(), rival = await open();
    await first.stage(packet("B"));
    const health = frame(await first.select());
    db.faults.push({op: "write"}, {op: "read"});
    await assert.rejects(rival.select(), /commit_unknown/);
    assert.equal(db.writes.length, 3);
    await assert.rejects(first.confirm(health), /stale_health/);
    assert.equal((await (await open()).select()).meta.version, "A");
});

test("missing pending and confirmed dependencies fall back to verified prior images", async () => {
    const {open} = await fixture();
    const app = await open();
    await app.stage(packet("B"));
    await app.replaceHelper("pending", null);
    const baseline = await app.select();
    assert.equal(baseline.meta.version, "A");
    assert.equal(baseline.reason, "missing_dependency");
    for (const version of ["B2", "B3"]) {
        await app.stage(packet(version));
        await app.confirm(frame(await app.select()));
    }
    for (const expected of ["B2", "A"]) {
        await app.replaceHelper("current", null);
        const restored = await app.select();
        assert.equal(restored.meta.version, expected);
        assert.equal(restored.reason, "missing_dependency");
        assert.equal(restored.attempt, null);
    }
});

test("a bad fallback cannot be started", async () => {
    const {open, db, files} = await fixture();
    const app = await open();
    await app.stage(packet("B"));
    db.faults.push({op: "write"});
    files.delete("baseline/Rule.dll");
    await assert.rejects(app.select(), /missing baseline/);
});

for (const fallback of ["B", "A"]) {
    test(`a verified quarantine abort on damaged B2 allows a read-only fallback to ${fallback}`, async () => {
        const {open, db, state} = await fixture();
        await confirmVersion(open, "B");
        const id = await confirmVersion(open, "B2");
        const app = await open();
        await app.replaceHelper("current", null);
        if (fallback === "A") await app.replaceHelper("previous", null);
        const before = structuredClone(db.data), writes = db.writes.length;
        const generation = state().generation;
        db.faults.push({op: "write"});
        const choice = await (await open()).select();
        assert.equal(choice.meta.version, fallback);
        assert.equal(choice.attempt, null);
        assert.equal(choice.generation, generation);
        assert.equal(choice.reason, "missing_dependency");
        assert.deepEqual(choice.fault, {phase: "quarantine", generation: generation + 1, id,
            event: "abort", error: null});
        assert.deepEqual(db.data, before);
        assert.equal(db.writes.length, writes + 1);
        assert.equal((await (await open()).select()).meta.version, fallback);
        assert.ok(state().quarantined.includes(id));
    });
}

for (const [reason, change] of [
    ["failed read", null],
    ["changed generation", data => ++data.get("state").generation],
    ["changed previous bytes", data => data.get("state").previous.packet.rule[0] ^= 1]
]) {
    test(`quarantine abort with ${reason} stops without a fallback or another write`, async () => {
        const {open, db} = await fixture();
        await confirmVersion(open, "B");
        const id = await confirmVersion(open, "B2");
        await (await open()).replaceHelper("current", null);
        const writes = db.writes.length;
        db.faults.push({op: "write", after: change});
        if (!change) db.faults.push({op: "read"});
        await assert.rejects((await open()).select(), error => {
            assert.match(error.message, /commit_unknown/);
            assert.equal(error.fault.phase, "quarantine");
            assert.equal(error.fault.id, id);
            return true;
        });
        assert.equal(db.faults.length, 0);
        assert.equal(db.writes.length, writes + 1);
    });
}

test("attempt and revoke both abort: use the verified fallback without starting this candidate", async () => {
    for (const fallback of ["A", "B"]) {
        const {open, state, db} = await fixture();
        const app = await open();
        if (fallback === "B") {
            await app.stage(packet("B"));
            await app.confirm(frame(await app.select()));
        }
        const {generation, id} = await app.stage(packet("C"));
        db.faults.push({op: "write"}, {op: "revoke"});
        const selected = await app.select();
        assert.equal(selected.meta.version, fallback);
        assert.equal(selected.reason, "attempt_aborted");
        assert.equal(selected.attempt, null);
        assert.deepEqual(selected.fault, {phase: "attempt", id, generation: generation + 1,
            event: "abort", error: null});
        assert.equal(db.data.has("permit"), false);
        assert.deepEqual(state().quarantined, [id]);
        assert.equal(db.faults.length, 0);
        assert.equal((await (await open()).select()).meta.version, fallback);
    }
});

test("revocation abort stops a competing page and fences off late confirmation", async () => {
    for (const repeated of [false, true]) {
        const {open, state, db} = await fixture();
        const old = await open(), rival = await open();
        await old.stage(packet("B"));
        const health = frame(await old.select());
        const before = state();
        db.faults.push({op: "revoke"});
        if (repeated) db.faults.push({op: "revoke"});
        await assert.rejects(rival.select(), /revoke_aborted/);
        assert.deepEqual(state(), before);
        assert.equal(db.data.has("permit"), repeated);
        assert.equal(db.faults.length, 0);
        await assert.rejects(old.confirm(health), /stale_health/);
        assert.equal((await (await open()).select()).meta.version, "A");
        assert.equal(state().generation, before.generation + 1);
    }
});

test("unreadable state after revoke abort must stop both pages without retrying or quarantining", async () => {
    const {open, state, db} = await fixture();
    const old = await open(), rival = await open();
    await old.stage(packet("B"));
    const health = frame(await old.select());
    const before = state();
    db.faults.push({op: "revoke"}, {op: "read"});
    await assert.rejects(rival.select(), /commit_unknown/);
    assert.deepEqual(state(), before);
    assert.equal(db.data.has("permit"), true);
    assert.equal(db.writes.length, 2);
    await assert.rejects(old.confirm(health), /stale_health/);
    assert.equal((await (await open()).select()).meta.version, "A");
});

test("request-only lock managers may read A but cannot stage an update", async () => {
    const {open, db} = await fixture();
    delete navigator.locks.query;
    const app = await open();
    assert.equal((await app.select()).meta.version, "A");
    await assert.rejects(app.stage(packet("B")), /lock_query_required/);
    assert.equal(db.data.size, 0);
    assert.equal(db.writes.length, 0);
});

test("missing query preserves pending bytes and runs only the verified prior selection", async () => {
    for (const previous of ["A", "B"]) {
        const {open, db, state} = await fixture();
        const app = await open();
        if (previous === "B") {
            await app.stage(packet("B"));
            await app.confirm(frame(await app.select()));
        }
        const {generation, id} = await app.stage(packet("C"));
        const before = state(), permit = db.data.get("permit");
        const query = navigator.locks.query;
        delete navigator.locks.query;
        const fallback = await (await open()).select();
        assert.equal(fallback.meta.version, previous);
        assert.equal(fallback.attempt, null);
        assert.equal(fallback.reason, "lock_query_required");
        assert.deepEqual(fallback.fault, {phase: "attempt", generation, id, event: "unavailable",
            error: "lock_query_required"});
        assert.deepEqual(state(), before);
        assert.equal(db.data.get("permit"), permit);
        navigator.locks.query = query;
        const next = await (await open()).select();
        assert.equal(next.meta.version, "C");
        assert.equal(next.generation, generation + 1);
    }
});

for (const fallback of ["B", "A", null]) {
    test(`missing query with damaged B2 and pending B3 allows only ${fallback ?? "a stop"}`, async () => {
        const {open, db, files} = await fixture();
        await confirmVersion(open, "B");
        await confirmVersion(open, "B2");
        const app = await open();
        const {id, generation} = await app.stage(packet("B3"));
        await app.replaceHelper("current", null);
        if (fallback !== "B") await app.replaceHelper("previous", null);
        if (!fallback) files.delete("baseline/Rule.dll");
        const before = structuredClone(db.data), writes = db.writes.length;
        const query = navigator.locks.query;
        delete navigator.locks.query;
        const selection = (await open()).select();
        if (fallback) {
            const choice = await selection;
            assert.equal(choice.meta.version, fallback);
            assert.equal(choice.attempt, null);
            assert.equal(choice.generation, generation);
            assert.equal(choice.reason, "lock_query_required");
            assert.deepEqual(choice.fault, {phase: "attempt", generation, id, event: "unavailable",
                error: "lock_query_required"});
        } else await assert.rejects(selection, /missing baseline/);
        assert.deepEqual(db.data, before);
        assert.equal(db.writes.length, writes);
        navigator.locks.query = query;
        const next = await open();
        const selected = await next.select();
        assert.equal(selected.id, id);
        assert.equal(await next.confirm(frame(selected)), generation + 2);
    });
}

test("losing query after selection cannot confirm or start a rival", async () => {
    const {open, state} = await fixture();
    const owner = await open(), rival = await open();
    await owner.stage(packet("B"));
    const health = frame(await owner.select());
    const before = state(), query = navigator.locks.query;
    delete navigator.locks.query;
    await assert.rejects(rival.select(), /lock_query_required/);
    await assert.rejects(owner.confirm(health), /lock_query_required/);
    assert.deepEqual(state(), before);
    navigator.locks.query = query;
    await assert.rejects(owner.confirm(health), /stale_health/);
    assert.equal((await rival.select()).meta.version, "A");
});

test("a broken query that does not expose the acquired lease never admits the candidate", async () => {
    const {open} = await fixture();
    const app = await open();
    await app.stage(packet("B"));
    navigator.locks.query = async () => ({held: []});
    await assert.rejects(app.select(), /attempt_lease_lost/);
    assert.equal((await (await open()).select()).meta.version, "A");
});
