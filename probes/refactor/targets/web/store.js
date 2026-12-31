// Business activation records are independent of the immutable runtime cache.
export const hash = async data => Array.from(new Uint8Array(await crypto.subtle.digest("SHA-256", data)),
    b => b.toString(16).padStart(2, "0")).join("");

export function check(condition, reason) {
    if (!condition) throw new Error(reason);
}

export async function bytes(path) {
    const response = await fetch(path, {cache: "no-store"});
    check(response.ok, "missing " + path);
    return new Uint8Array(await response.arrayBuffer());
}

export async function download(root) {
    const [manifest, signature, rule, helper] = await Promise.all([
        bytes(root + "/manifest.json"), bytes(root + "/manifest.sig"), bytes(root + "/Rule.dll"),
        root === "baseline" ? null : bytes(root + "/Eligibility.dll")
    ]);
    return {manifest, signature, rule, helper};
}

function base64(data) {
    if (!data) return "";
    let result = "";
    for (let i = 0; i < data.length; i += 8192)
        result += String.fromCharCode(...data.subarray(i, i + 8192));
    return btoa(result);
}

async function verifier(app) {
    const {contract, key} = JSON.parse(new TextDecoder().decode(await bytes("client.json")));
    const issuer = await crypto.subtle.importKey("spki", Uint8Array.from(atob(key), c => c.charCodeAt(0)),
        {name: "ECDSA", namedCurve: "P-256"}, false, ["verify"]);
    check(contract.target === "browser-wasm" && contract.runtime === app.Runtime(), "runtime");
    const content = await bytes("scores.json");
    check(await hash(content) === contract.content, "content");
    const fields = [...Object.keys(contract), "version", "module", "eligibility"].sort();
    return async packet => {
        const {manifest, signature, rule, helper} = packet;
        check(manifest?.length > 0 && manifest.length <= 16384 && signature?.length === 64, "manifest");
        check(await crypto.subtle.verify({name: "ECDSA", hash: "SHA-256"}, issuer, signature, manifest),
            "signature");
        const json = new TextDecoder("utf-8", {fatal: true}).decode(manifest);
        const meta = JSON.parse(json);
        // RFBOOT signs the unique, sorted, compact serialization of the complete manifest.
        check(fields.every(k => typeof meta[k] === "string") && JSON.stringify(meta, fields) === json,
            "manifest");
        for (const [name, value] of Object.entries(contract)) check(meta[name] === value, name);
        check(/^[A-Za-z0-9]{1,64}$/.test(meta.version), "version");
        check(rule?.length > 0 && rule.length <= (4 << 20) && await hash(rule) === meta.module, "module");
        if (meta.eligibility) {
            check(helper?.length > 0 && helper.length <= (4 << 20), "missing_dependency");
            check(await hash(helper) === meta.eligibility, "dependency_digest");
        } else check(!helper, "unexpected_dependency");
        const images = [base64(rule), base64(helper)];
        app.Inspect(...images);
        return {id: await hash(manifest), images, meta, content: new TextDecoder().decode(content)};
    };
}

// Store bytes and the activation record together. Each transition waits for
// transaction completion. Web Locks serialize writers across independent tabs.
export async function openStore(app) {
    const verify = await verifier(app);
    const db = await new Promise((resolve, reject) => {
        const request = indexedDB.open("nova-activation", 1);
        request.onupgradeneeded = () => request.result.createObjectStore("launch");
        request.onsuccess = () => resolve(request.result);
        request.onerror = () => reject(request.error);
    });
    function record(write) {
        return new Promise((resolve, reject) => {
            const tx = db.transaction("launch", write ? "readwrite" : "readonly", {durability: "strict"});
            const store = tx.objectStore("launch");
            const request = write ? store.put(write, "state") : store.get("state");
            tx.onabort = () => reject(tx.error);
            tx.oncomplete = () => resolve(request.result);
        });
    }
    const locked = action => navigator.locks.request("nova-activation", async () =>
        action(await record() ?? {generation: 0, pending: null, current: null, previous: null,
            attempt: null, quarantined: []}));
    async function commit(state) {
        ++state.generation;
        await record(state);
    }
    async function open(slot) {
        const choice = await verify(slot.packet);
        check(choice.id === slot.id, "candidate_changed");
        return choice;
    }
    async function reject(state, slot) {
        state.quarantined.push(slot.id);
        state.pending = state.attempt = null;
        await commit(state);
    }
    return {
        stage: packet => locked(async state => {
            const {id} = await verify(packet);
            check(!state.pending && !state.attempt && state.current?.id !== id, "busy");
            check(!state.quarantined.includes(id), "quarantined");
            state.pending = {packet, id};
            await commit(state);
            return {generation: state.generation, id};
        }),
        select: () => locked(async state => {
            let reason = null;
            let choice;
            if (state.pending) {
                if (state.attempt) reason = "unconfirmed";
                else {
                    try { choice = await open(state.pending); }
                    catch (err) { reason = err.message; }
                }
                if (reason) await reject(state, state.pending);
                else {
                    state.attempt = crypto.randomUUID();
                    // A failed commit ends this launch before any business code can execute.
                    await commit(state);
                }
            }
            while (!choice && state.current) {
                try { choice = await open(state.current); }
                catch (err) {
                    reason = err.message;
                    const bad = state.current;
                    state.current = state.previous;
                    state.previous = null;
                    await reject(state, bad);
                }
            }
            choice ??= await verify(await download("baseline"));
            return {...choice, generation: state.generation, attempt: state.attempt, reason};
        }),
        confirm: health => locked(async state => {
            check(state.pending && state.attempt && state.attempt === health.attempt &&
                state.generation === health.generation && health.frame === 1 &&
                health.id === state.pending.id, "stale_health");
            await open(state.pending);
            state.previous = state.current;
            state.current = state.pending;
            state.attempt = state.pending = null;
            await commit(state);
            return state.generation;
        }),
        // Fault injection mutates only persisted bytes. The selectors, trust
        // root and launch receipts are exactly the same as on the happy path.
        replaceHelper: (slot, bytes) => locked(async state => {
            state[slot].packet.helper = bytes;
            await record(state);
        })
    };
}
