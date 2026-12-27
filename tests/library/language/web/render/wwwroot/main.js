const browser = typeof document !== "undefined";
const canvas = browser ? document.getElementById("canvas") : null;
const mode = browser ? new URL(location.href).searchParams.get("game") : process.argv[2];
if (mode !== "managed" && mode !== "native") throw Error("expected native or managed");
const frames = [];
const contexts = [];
const opts = browser ? {canvas} : {};

async function load(name) {
    const url = new URL(name, import.meta.url);
    if (!browser) return (await import("node:fs/promises")).readFile(url);
    const response = await fetch(url);
    if (!response.ok) throw Error("load failed " + name);
    return new Uint8Array(await response.arrayBuffer());
}

let originalContext;
function surfaceIntact() {
    return canvas.isConnected && document.getElementById("canvas") === canvas &&
        canvas.width === 64 && canvas.height === 32 && originalContext &&
        canvas.getContext("webgl2") === originalContext && !originalContext.isContextLost() &&
        originalContext.drawingBufferWidth === 64 && originalContext.drawingBufferHeight === 32;
}

function context() {
    const gl = canvas.getContext("webgl2");
    if (!(gl instanceof WebGL2RenderingContext) || gl.isContextLost()) throw Error("no WebGL 2");
    originalContext = gl;
    const debug = gl.getExtension("WEBGL_debug_renderer_info");
    if (!debug) throw Error("renderer unavailable");
    contexts.push({version: gl.getParameter(gl.VERSION), vendor: gl.getParameter(debug.UNMASKED_VENDOR_WEBGL),
                   renderer: gl.getParameter(debug.UNMASKED_RENDERER_WEBGL),
                   width: gl.drawingBufferWidth, height: gl.drawingBufferHeight});
}

async function game() {
    if (mode === "native") {
        const module = await (await import("./native.mjs")).default(opts);
        return {fs: module.FS, start: () => module._NovaRenderStart(0), tick: () => module._NovaRenderTick()};
    }
    const {dotnet} = await import("./_framework/dotnet.js");
    const runtime = await dotnet.withModuleConfig(opts).create();
    const name = runtime.getConfig().mainAssemblyName;
    if (await runtime.runMain(name, []) !== 0) throw Error("managed setup failed");
    const api = (await runtime.getAssemblyExports(name)).Nova.Web.Render;
    return {fs: runtime.Module.FS, start: api.Start, tick: api.Tick};
}

const app = await game();
app.fs.mkdir("/pack");
for (const name of ["delivery.json", "catalog.json", "startup.pack", "onDemand.pack"]) {
    const bytes = await load("pack/" + name);
    app.fs.writeFile("/pack/" + name, bytes);
}
let status = app.start();
let ticks = 0;
while (status === 1) {
    if (++ticks > 900) throw Error("drain did not complete");
    if (browser) frames.push(await new Promise(requestAnimationFrame));
    status = app.tick();
    if (browser && ticks === 1 && status === 1) context();
    if (browser && !surfaceIntact()) throw Error("canvas or WebGL context changed");
}
if (browser) {
    frames.push(await new Promise(requestAnimationFrame));
    frames.push(await new Promise(requestAnimationFrame));
    if (!surfaceIntact()) throw Error("canvas changed at shutdown");
    globalThis.novaRender = {frames, contexts, ticks, status, mode};
    globalThis.novaSurfaceIntact = surfaceIntact;
}
console.log("EXIT status=" + status + " ticks=" + ticks);
if (status !== 0) {
    if (browser) throw Error("render failed " + status);
    process.exitCode = status;
} else {
    console.log("NovaHaloRender OK");
}
