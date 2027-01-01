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

// Only an abort event proves that a transaction rolled back. In particular,
// tx.abort() after put success can leave tx.error null.
class TransactionAbort extends Error {
    constructor(phase, generation, id, error) {
        super(phase + "_aborted", {cause: error});
        this.fault = {phase, generation, id, event: "abort", error: error?.name ?? null};
    }
}

function sameSlot(a, b) {
    if (!a || !b) return a === b;
    if (a.id !== b.id || a.permit !== b.permit || !a.packet || !b.packet) return false;
    return ["manifest", "signature", "rule", "helper"].every(key => {
        const x = a.packet[key], y = b.packet[key];
        return x === y || (x instanceof Uint8Array && y instanceof Uint8Array &&
            x.length === y.length && x.every((byte, i) => byte === y[i]));
    });
}

function sameState(a, b) {
    return a.generation === b.generation && a.attempt === b.attempt &&
        Array.isArray(b.quarantined) && a.quarantined.length === b.quarantined.length &&
        a.quarantined.every((id, i) => id === b.quarantined[i]) &&
        ["pending", "current", "previous"].every(k => sameSlot(a[k], b[k]));
}

// The initial frame is produced outside the writer lock. A short-lived lock
// lets a new document fence off that frame even when storage cannot be written.
// The unique attempt name is never reused. No owner survives a closed document.
const leaseName = attempt => "nova-attempt-" + attempt;
const canCheckLease = () => typeof navigator.locks.query === "function";

async function requireLease(attempt, reason) {
    check(canCheckLease(), "lock_query_required");
    const {held} = await navigator.locks.query();
    check(held.some(lock => lock.name === leaseName(attempt)), reason);
}

async function holdLease(attempt) {
    const name = leaseName(attempt);
    let release;
    await new Promise((acquired, reject) => {
        navigator.locks.request(name, {ifAvailable: true}, lock => {
            check(lock, "attempt_busy");
            return new Promise(done => {
                release = done;
                acquired();
            });
        }).catch(error => {
            // A steal rejects the request even though its callback ran.
            release?.();
            reject(error);
        });
    });
    try {
        await requireLease(attempt, "attempt_lease_lost");
        return release;
    } catch (error) {
        release();
        throw error;
    }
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
    function record(phase, state, id) {
        return new Promise((resolve, reject) => {
            const read = phase === "read";
            const tx = db.transaction("launch", read ? "readonly" : "readwrite", {durability: "strict"});
            const store = tx.objectStore("launch");
            tx.onabort = () => reject(new TransactionAbort(phase, state?.generation, id, tx.error));
            try {
                if (read) {
                    const value = store.get("state"), grant = store.get("permit");
                    tx.oncomplete = () => resolve({state: value.result ?? {
                        generation: 0, pending: null, current: null, previous: null,
                        attempt: null, quarantined: []
                    }, permit: grant.result});
                } else {
                    // Grant readiness atomically. Revocation is independent of
                    // the larger quarantine write, which may run out of space.
                    if (phase === "ready") store.put(state.pending.permit, "permit");
                    if (phase === "confirm" || phase === "revoke" || phase === "quarantine")
                        store.delete("permit");
                    if (phase !== "revoke") store.put(state, "state");
                    tx.oncomplete = () => resolve();
                }
            } catch (error) {
                // A synchronous request failure must not commit partial writes.
                try { tx.abort(); } catch { reject(error); }
            }
        });
    }
    const locked = action => navigator.locks.request("nova-activation", async () =>
        action(await record("read")));
    async function commit(phase, state, change, id) {
        const next = {...state, ...change, generation: state.generation + 1};
        check(Number.isSafeInteger(next.generation), "generation");
        await record(phase, next, id);
        return next;
    }
    async function rollback(error, before, permit) {
        if (error instanceof TransactionAbort) {
            // The writer lock remains held through this *new* transaction.
            // A changed or unreadable record is not permission to overwrite it.
            const after = await record("read").catch(() => null);
            if (after && after.permit === permit && sameState(before, after.state)) return error.fault;
        }
        const failure = new Error("commit_unknown: " + (error?.message ?? "transaction"), {cause: error});
        failure.fault = error?.fault;
        throw failure;
    }
    async function open(slot) {
        const choice = await verify(slot.packet);
        check(choice.id === slot.id, "candidate_changed");
        return choice;
    }
    function quarantine(state, slot, change) {
        return commit("quarantine", state, {...change, quarantined: [...state.quarantined, slot.id]}, slot.id);
    }
    // A receipt copied to another tab is not authority to confirm this launch.
    let activeAttempt = null;
    let releaseLease;
    return {
        stage: packet => locked(async ({state}) => {
            check(canCheckLease(), "lock_query_required");
            const {id} = await verify(packet);
            check(!state.pending && !state.attempt && state.current?.id !== id, "busy");
            check(!state.quarantined.includes(id), "quarantined");
            const pending = {packet, id, permit: crypto.randomUUID()};
            const next = await commit("ready", state, {pending}, id);
            return {generation: next.generation, id};
        }),
        select: () => locked(async ({state, permit}) => {
            releaseLease?.();
            activeAttempt = null;
            let reason = null;
            let choice, fault;
            if (state.pending) {
                const {id} = state.pending;
                if (!canCheckLease()) {
                    // Never enter an attempt that cannot be fenced. A ready
                    // packet may still be used later by a capable document.
                    check(!state.attempt, "lock_query_required");
                    const previous = state.current ? await open(state.current) : await verify(await download("baseline"));
                    const generation = state.generation;
                    return {...previous, generation, attempt: null, reason: "lock_query_required",
                        fault: {phase: "attempt", generation, id, event: "unavailable", error: "lock_query_required"}};
                }
                if (state.attempt || !permit || permit !== state.pending.permit) reason = "unconfirmed";
                else {
                    try { choice = await open(state.pending); }
                    catch (err) { reason = err.message; }
                }
                if (choice) {
                    const attempt = crypto.randomUUID();
                    try {
                        state = await commit("attempt", state, {attempt}, id);
                    } catch (error) {
                        fault = await rollback(error, state, permit);
                        reason = "attempt_aborted";
                        choice = null;
                    }
                    if (choice) {
                        releaseLease = await holdLease(attempt);
                        activeAttempt = attempt;
                    }
                }
                if (!choice) {
                    if (state.attempt)
                        await navigator.locks.request(leaseName(state.attempt), {steal: true}, () => {});
                    if (permit) {
                        try {
                            await record("revoke", state, id);
                            permit = undefined;
                        } catch (error) {
                            const denied = await rollback(error, state, permit);
                            if (state.attempt) {
                                // An older page may have run this rule. Retire
                                // its permission, but do not run a rival here.
                                try { await record("revoke", state, id); }
                                catch (retry) { await rollback(retry, state, permit); }
                                throw error;
                            }
                            // No attempt ever committed. Quarantine and remove
                            // the permit together, preserving the original fault.
                            fault ??= denied;
                        }
                    }
                    try {
                        state = await quarantine(state, state.pending, {pending: null, attempt: null});
                    } catch (error) {
                        const denied = await rollback(error, state, permit);
                        fault ??= denied;
                        // If a separate permit was revoked, the next launch
                        // can retry quarantine without executing the candidate.
                    }
                }
            }
            while (!choice && state.current) {
                try { choice = await open(state.current); }
                catch (err) {
                    reason = err.message;
                    state = await quarantine(state, state.current, {current: state.previous, previous: null});
                }
            }
            choice ??= await verify(await download("baseline"));
            return {...choice, generation: state.generation, attempt: activeAttempt, reason, fault};
        }),
        confirm: health => locked(async ({state, permit}) => {
            check(state.pending && permit && permit === state.pending.permit && activeAttempt &&
                state.attempt === activeAttempt && state.attempt === health?.attempt &&
                state.generation === health.generation && health.frame === 1 &&
                health.id === state.pending.id, "stale_health");
            const attempt = activeAttempt;
            activeAttempt = null;
            try { await requireLease(attempt, "stale_health"); }
            finally { releaseLease(); }
            await open(state.pending);
            const next = await commit("confirm", state, {previous: state.current,
                current: state.pending, attempt: null, pending: null}, health.id);
            return next.generation;
        }),
        // Fault injection mutates only persisted bytes. The selectors, trust
        // root and launch receipts are exactly the same as on the happy path.
        replaceHelper: (slot, bytes) => locked(async ({state}) => {
            state[slot].packet.helper = bytes;
            await record("inject", state, state[slot].id);
        })
    };
}
