import {load} from "./bootstrap.js";

const canvas = document.getElementById("canvas");
const status = document.getElementById("status");
const quit = document.getElementById("quit");
const listeners = new AbortController();
const focus = 1, visible = 2, lost = 4, sized = 8, cancel = 16;
const press = 0, release = 1, capture = 2, uncapture = 3;
let host, gl, failure, request;
let width = 0, height = 0, flags = -1, frame = 0;
let started = false, closing = false, cached = false, unavailable = false, lostAtStop = false;
let held = false, pointer = null, retry = false;

function report(event, details) {
    console.info("NOVA_WEB " + JSON.stringify({event, nowMs: performance.now(), frame, ...details}));
}

function listen(target, event, callback) {
    target.addEventListener(event, e => {
        if (closing || !e.isTrusted) return;
        try {
            callback(e);
        } catch (error) {
            fail(error);
        }
    }, {signal: listeners.signal});
}

function owned() {
    if (!canvas.isConnected || document.getElementById("canvas") !== canvas ||
        (gl && (canvas.getContext("webgl2") !== gl || gl.canvas !== canvas))) {
        throw Error("canvas or WebGL2 context replaced");
    }
    if (closing && gl && gl.isContextLost() && !lostAtStop) throw Error("context lost during shutdown");
    if (canvas.width !== width || canvas.height !== height ||
        (gl && !gl.isContextLost() && (gl.drawingBufferWidth !== width || gl.drawingBufferHeight !== height))) {
        throw Error("unexpected canvas size");
    }
}

function releaseInput() {
    held = false;
    const id = pointer;
    pointer = null;
    if (id !== null && canvas.hasPointerCapture(id)) canvas.releasePointerCapture(id);
}

function dimensions() {
    const rect = canvas.getBoundingClientRect();
    const dpr = window.devicePixelRatio;
    if (!Number.isFinite(dpr) || dpr <= 0) throw Error("invalid device scale");
    return [Math.round(rect.width * dpr), Math.round(rect.height * dpr)];
}

function resize(w, h) {
    // RGBA8 bytes must fit in a wasm32 size_t. The backend validates the live GL extent.
    if (!Number.isSafeInteger(w) || !Number.isSafeInteger(h) || w <= 0 || h <= 0 || w * h > 0x3fffffff) {
        throw Error("unsupported canvas size");
    }
    if (canvas.width !== w) canvas.width = w;
    if (canvas.height !== h) canvas.height = h;
    width = w;
    height = h;
    owned();
}

// State changes run between frames, including when a hidden document gets no RAF.
function sync(interrupted = false) {
    if (!started || closing) return false;
    owned();
    const [w, h] = dimensions();
    const hasSize = w > 0 && h > 0;
    const missing = unavailable || gl.isContextLost();
    const next = (document.hasFocus() ? focus : 0) | (!document.hidden && !cached ? visible : 0) |
                 (missing ? lost : 0) | (hasSize ? sized : 0);
    const changed = hasSize && !missing && (width !== w || height !== h);
    if (changed) {
        resize(w, h);
        report("resize", {width, height, dpr: window.devicePixelRatio});
    }
    const active = next === (focus | visible | sized);
    if (interrupted || changed || flags !== next || retry) {
        if (interrupted || changed || !active) releaseInput();
        flags = next;
        const result = host.State(next | (interrupted ? cancel : 0), width, height);
        if (result !== 0 && result !== 1) throw Error("state failed " + result);
        retry = result === 1;
        status.textContent = missing ? "等待图形恢复…" : active ? "" : "已暂停";
    }
    return active && !retry;
}

function input(kind, code, x, y) {
    const result = host.Input(kind, code, x, y);
    if (result === 6) {
        // Input receipts share a bounded queue. Cancel the incomplete sequence,
        // including held state, before accepting fresh presses.
        report("inputCapacity", {kind, code});
        sync(true);
        return;
    }
    if (result !== 0) throw Error("input failed " + result);
}

function keyboard(e) {
    if (e.code === "Escape" && e.type === "keydown") {
        stop("escape");
        return;
    }
    if (e.code !== "Space") return;
    if (e.type === "keydown" && (e.target === quit || e.altKey || e.ctrlKey || e.metaKey)) return;
    if (e.type === "keyup" && !held) return;
    e.preventDefault();
    if (e.repeat || !sync() || (e.type === "keydown") === held) return;
    held = !held;
    report(e.type, {code: e.code});
    input(held ? press : release, 0, 0, 0);
}

function point(e) {
    if (!e.isPrimary || e.button !== 0 || !sync()) return;
    const down = e.type === "pointerdown";
    if (down ? pointer !== null : pointer !== e.pointerId) return;
    const bounds = canvas.getBoundingClientRect();
    const x = Math.floor((e.clientX - bounds.left) * width / bounds.width);
    const y = Math.floor((e.clientY - bounds.top) * height / bounds.height);
    if (down && (x < 0 || x >= width || y < 0 || y >= height)) return;
    e.preventDefault();
    if (down) {
        canvas.focus({preventScroll: true});
        canvas.setPointerCapture(e.pointerId);
        pointer = e.pointerId;
    } else {
        pointer = null;
        if (canvas.hasPointerCapture(e.pointerId)) canvas.releasePointerCapture(e.pointerId);
    }
    report(e.type, {pointerId: e.pointerId, pointerType: e.pointerType, x, y, clientX: e.clientX, clientY: e.clientY,
        left: bounds.left, top: bounds.top, cssWidth: bounds.width, cssHeight: bounds.height, width, height});
    input(down ? capture : uncapture, 1, x, y);
}

function cancelPointer(e) {
    if (pointer !== e.pointerId) return;
    report(e.type, {pointerId: e.pointerId});
    sync(true);
}

function events() {
    listen(window, "keydown", keyboard);
    listen(window, "keyup", keyboard);
    listen(canvas, "pointerdown", point);
    listen(canvas, "pointerup", point);
    listen(canvas, "pointercancel", cancelPointer);
    listen(canvas, "lostpointercapture", cancelPointer);
    for (const name of ["blur", "focus"]) {
        listen(window, name, () => {
            report(name);
            sync();
        });
    }
    listen(document, "visibilitychange", () => {
        report("visibilitychange", {hidden: document.hidden});
        sync();
    });
    listen(canvas, "webglcontextlost", e => {
        e.preventDefault();
        unavailable = true;
        report(e.type);
        sync();
    });
    listen(canvas, "webglcontextrestored", e => {
        if (gl.isContextLost()) throw Error("restore event with lost context");
        unavailable = false;
        report(e.type);
        sync();
    });
}

function run(ms) {
    if (closing) return;
    try {
        sync();
        const result = host.Tick(ms);
        if (result === 0) {
            ++frame;
        } else if (result === 8 && gl.isContextLost()) {
            // SDK dispatch ran once. This frame has no presentation receipt.
            ++frame;
            sync();
        } else if (result !== 1) {
            throw Error("tick failed " + result);
        } else if (gl.isContextLost()) {
            sync();
        }
        owned();
        request = requestAnimationFrame(run);
    } catch (error) {
        fail(error);
    }
}

function remember(error) {
    if (!failure) {
        failure = String(error);
        report("error", {message: failure});
    }
}

function fail(error) {
    remember(error);
    stop("error");
}

function finish(result) {
    if (gl) {
        try { owned(); } catch (error) { remember(error); }
    }
    const ok = result === 0 && !failure;
    status.textContent = ok ? "已退出" : "运行失败";
    report("stopped", {ok, status: result});
}

function drain() {
    if (gl) {
        try { owned(); } catch (error) { remember(error); }
    }
    try {
        const result = started ? host.Stop() : 0;
        // Keep the original surface alive. Never wait synchronously for a WebGL fence.
        if (result === 1) {
            setTimeout(drain, 16);
            return;
        }
        if (result !== 0) remember(Error("stop failed " + result));
        finish(result);
    } catch (error) {
        remember(error);
        finish(-1);
    }
}

function stop(reason) {
    if (closing) return;
    lostAtStop = Boolean(gl && gl.isContextLost() && (flags & lost));
    closing = true;
    report("quit", {reason});
    quit.disabled = true;
    listeners.abort();
    if (request !== undefined) cancelAnimationFrame(request);
    releaseInput();
    status.textContent = "正在退出…";
    drain();
}

async function start() {
    listen(quit, "click", () => stop("button"));
    listen(window, "pagehide", e => {
        if (!e.persisted) return stop("pagehide");
        cached = true;
        sync();
    });
    listen(window, "pageshow", () => {
        cached = false;
        sync();
    });

    const module = await load(canvas);
    if (closing) return;
    for (const directory of ["p", "q"]) {
        module.FS.mkdir("/" + directory);
        for (const file of ["delivery.json", "catalog.json", "startup.pack", "onDemand.pack"]) {
            const path = directory + "/" + file;
            const response = await fetch(new URL(path, import.meta.url), {signal: listeners.signal});
            if (!response.ok) throw Error(path + " HTTP " + response.status);
            const bytes = await response.arrayBuffer();
            if (closing) return;
            module.FS.writeFile("/" + path, new Uint8Array(bytes));
        }
    }
    resize(...dimensions());
    host = module;
    started = true;
    const result = host.Start(width, height);
    if (result !== 0) throw Error("startup failed " + result);
    // The graphics backend must choose context attributes before JS can inspect it.
    gl = canvas.getContext("webgl2");
    if (!(gl instanceof WebGL2RenderingContext)) throw Error("WebGL2 unavailable");
    report("startup", {language: host.language, profile: host.profile, width, height, dpr: window.devicePixelRatio});
    events();
    sync();
    request = requestAnimationFrame(run);
}

try {
    await start();
} catch (error) {
    if (!closing) fail(error);
}
