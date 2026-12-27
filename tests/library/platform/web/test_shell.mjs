import assert from "node:assert/strict";
import fs from "node:fs/promises";
import vm from "node:vm";

// Control-flow tests only. A simulated DOM and host cannot establish real input,
// WebGL2 availability, performance, presentation or a hardware device result.
const original = new URL("../../../../templates/library/web/main.js", import.meta.url);
const source = await fs.readFile(process.argv[2] || original, "utf8");
const code = source.replace(/import .*? from "\.\/bootstrap\.js";/, "")
                   .replaceAll("import.meta.url", '"https://test.local/build/main.js"');
let checks = 0;
function expect(condition, message) {
    assert.equal(Boolean(condition), true, message);
    checks++;
}
class Target {
    constructor() { this.events = new Map(); }
    addEventListener(name, cb, options = {}) {
        const set = this.events.get(name) || new Set();
        this.events.set(name, set.add(cb));
        options.signal?.addEventListener("abort", () => set.delete(cb), {once:true});
    }
    removeEventListener(name, cb) { this.events.get(name)?.delete(cb); }
    send(type, values = {}) {
        const e = {type, target:this, isTrusted:true, preventDefault() { this.defaultPrevented = true; }, ...values};
        for (const cb of this.events.get(type) || []) cb(e);
        return e;
    }
    count() { return [...this.events.values()].reduce((total, each) => total + each.size, 0); }
}
async function fixture({badFile = false, badStart = false, full = false, badStop = false, interruption} = {}) {
    const document = new Target();
    const window = new Target();
    const canvas = new Target();
    const quit = new Target();
    const status = new Target();
    const nodes = {canvas, quit, status};
    let started = false, clock = 80, lost = false, frames = 0, stops = 0, active = false, context = null;
    let focused = true;
    const queue = new Map();
    const receipts = [], calls = [], inputs = [], files = [];
    let request = 0;
    const schedule = callback => { queue.set(++request, callback); return request; };
    const rect = {left:20, top:42, width:640, height:360};
    Object.assign(document, {
        hidden:false, visibilityState:"visible", hasFocus:() => focused,
        getElementById:name => nodes[name], querySelector:key => nodes[key.slice(1)]
    });
    let capture = null;
    Object.assign(canvas, {
        isConnected: true, width:640, height:360,
        getBoundingClientRect:() => rect, getContext:() => {assert.ok(started, "JS claimed GL before graphics opened");return context;},
        focus:() => {}, setPointerCapture:id => {capture = id;}, hasPointerCapture:id => capture === id,
        releasePointerCapture:id => {if (capture === id) { capture = null; canvas.send("lostpointercapture",{pointerId:id}); }}
    });
    class WebGL2RenderingContext {
        get canvas() { return canvas; }
        get drawingBufferWidth() { return lost ? 0 : canvas.width; }
        get drawingBufferHeight() { return lost ? 0 : canvas.height; }
        getExtension() { return null; }
        getParameter() { return "simulated"; }
        isContextLost() { return lost; }
    }
    context = new WebGL2RenderingContext();
    const client = {
        FS:{mkdir(){}, writeFile(path) {files.push(path);}},
        Start(w,h) {
            started = true;
            calls.push(["start", w,h]);
            return badStart ? 9 : 0;
        },
        State(flags,w,h) {
            active = (flags & 15) === 11;
            calls.push(["state",flags,w,h]);
            return 0;
        },
        Input(kind,code,x,y) {
            expect(active,"unexpected input while paused");
            if (full) { full = false; return 6; }
            inputs.push({kind,code,x,y});
            return 0;
        },
        Tick(ms) {
            expect(!stops,"frame during drain");
            if (interruption && frames===1) {
                const consumed = interruption === "after-dispatch";
                lost = interruption !== "unrelated";
                interruption = null;
                if (consumed) ++frames;
                return consumed || !lost ? 8 : 1;
            }
            if (active) ++frames;
            calls.push(["tick",ms,active]);
            return active ? 0 : 1;
        },
        Stop() { calls.push(["stop"]); return ++stops < 3 ? 1 : badStop ? 9 : 0; }
    };
    Object.assign(window,{
        document, load:async () => client, window, devicePixelRatio:2, URL, AbortController, Uint8Array,
        console:{log:(...s)=>receipts.push(s),info:(...s)=>receipts.push(s),error:(...s)=>receipts.push(s),warn:(...s)=>receipts.push(s)},
        requestAnimationFrame:schedule, cancelAnimationFrame:id=>queue.delete(id),
        setTimeout:schedule, clearTimeout:id=>queue.delete(id),
        performance:{now:()=>clock}, WebGL2RenderingContext,
        HTMLCanvasElement:Target, fetch:async () => ({ok:!badFile, status:badFile ? 404 : 200, arrayBuffer:async () => new ArrayBuffer(3)})
    });
    await vm.runInNewContext("(async()=>{" + code + "})()",window);
    await new Promise(resolve => setImmediate(resolve));
    function tick(n=1) {
        while (n-- > 0 && queue.size) {
            const [id,fn] = queue.entries().next().value;
            queue.delete(id);
            fn(clock += 16.25);
        }
    }
    return {
        window,document,nodes,canvas,quit,status,rect,receipts,calls,inputs,files,tick,
        frameCount:() => frames, stopCount:() => stops, scheduled:() => queue.size,
        listeners:() => window.count() + document.count() + canvas.count() + quit.count(),
        hasCapture:() => capture !== null, setContext:gl => {context = gl;},
        focus:value => {focused = value; window.send(value ? "focus" : "blur");},
        visible:value => {document.hidden = !value; document.visibilityState = value ? "visible" : "hidden"; document.send("visibilitychange");},
        loss:value => {lost = value; return canvas.send(value ? "webglcontextlost" : "webglcontextrestored");}
    };
}
{
    const f = await fixture();
    f.tick(2);
    expect(f.frameCount()===2,"initial RAF");
    assert.deepEqual(f.files,["/p/delivery.json","/p/catalog.json","/p/startup.pack","/p/onDemand.pack",
                               "/q/delivery.json","/q/catalog.json","/q/startup.pack","/q/onDemand.pack"]);
    expect(f.canvas.width===1280 && f.canvas.height===720,"DPR conversion");
    f.window.send("keydown",{code:"Space"});
    f.window.send("keydown",{code:"Space",repeat:true});
    f.window.send("keyup",{code:"Space"});
    expect(f.inputs.length===2,"keyboard repeat");
    f.window.send("keydown",{code:"Space",isTrusted:false});
    expect(f.inputs.length===2,"synthetic");
    const mouse = {clientX:340, clientY:222, isPrimary:true, button:0, pointerId:9, pointerType:"mouse"};
    f.canvas.send("pointerdown",mouse);
    expect(f.hasCapture(),"native pointer capture");
    f.canvas.send("pointerup",{...mouse,clientX:-20});
    expect(!f.hasCapture() && f.inputs.length===4 && f.inputs[2].x===640 && f.inputs[2].y===360, "pointer map and release");
    f.canvas.send("pointerdown",{...mouse,pointerType:"touch"});
    f.canvas.send("pointercancel",mouse);
    expect(!f.hasCapture() && f.calls.some(c=>c[0]==="state" && c[1]&16),"cancellation");
    f.canvas.send("pointerup",mouse);
    f.canvas.send("pointerdown",{...mouse,isPrimary:false});
    expect(f.inputs.length===5,"stale release and secondary touch");
    f.window.send("keydown",{code:"Space"});
    f.focus(false); f.visible(false);
    f.tick(2);
    f.window.send("keyup",{code:"Space"});
    f.focus(true); f.tick();
    expect(f.frameCount()===2 && f.inputs.length===6,"hidden and stale release");
    f.visible(true); f.tick(2);
    expect(f.frameCount()===4,"visible restore");
    f.rect.width=512; f.rect.height=288; f.tick();
    expect(f.canvas.width===1024 && f.canvas.height===576 && f.frameCount()===5,"same-canvas resize");
    f.rect.width=0; f.tick();
    expect(f.frameCount()===5,"zero extent");
    f.rect.width=512; f.tick();
    expect(f.frameCount()===6,"nonzero restore");
    expect(f.loss(true).defaultPrevented,"permit browser restore");
    f.tick(3); expect(f.frameCount()===6,"lost context");
    f.loss(false); f.tick(); expect(f.frameCount()===7,"restored");
    f.window.send("pagehide",{persisted:true}); f.tick();
    expect(f.frameCount()===7 && !f.stopCount(),"bfcache");
    f.window.send("pageshow",{persisted:true}); f.tick();
    expect(f.frameCount()===8,"bfcache resume");
    f.quit.send("click"); f.tick(10);
    expect(f.stopCount()===3 && !f.scheduled() && !f.listeners(),"bounded shutdown");
}
{
    const f = await fixture({full:true});
    f.window.send("keydown",{code:"Space"});
    expect(f.inputs.length===0 && f.calls.some(c=>c[0]==="state" && c[1]&16),"capacity cancels incomplete input");
    f.window.send("keydown",{code:"Space"});
    f.window.send("keyup",{code:"Space",ctrlKey:true});
    expect(f.inputs.length===2 && f.inputs[0].kind===0 && f.inputs[1].kind===1,"retry and modified release");
    f.window.send("keydown",{code:"Escape"});
    f.tick(8);
    expect(!f.scheduled() && !f.listeners(),"keyboard stop");
}
for (const interruption of ["before-dispatch", "after-dispatch", "unrelated"]) {
    const f = await fixture({interruption});
    f.tick(4);
    if (interruption === "unrelated") {
        expect(f.stopCount()===3 && !f.listeners(), "unrelated cancellation stays fatal");
        continue;
    }
    const consumed = interruption === "after-dispatch" ? 2 : 1;
    expect(f.frameCount()===consumed && !f.stopCount(), "stop dispatch on physical loss before browser event");
    f.loss(true);
    f.tick(2);
    expect(f.frameCount()===consumed, "no frame replay before restore");
    f.loss(false);
    f.tick();
    expect(f.frameCount()===consumed+1, "dispatch after restore");
    f.quit.send("click");
    f.tick(6);
    const report = JSON.parse(f.receipts.at(-1)[0].slice("NOVA_WEB ".length));
    expect(report.ok && report.frame===consumed+1, "interrupted frame counted exactly once");
}
for (const kind of ["badFile","badStart","badStop","canvas","context","late-canvas","late-context","late-size",
                    "late-loss","hidden-stop","exit-loss"]) {
    const f = await fixture({[kind]:true});
    if (kind==="canvas") f.nodes.canvas = null;
    if (kind==="context") f.setContext(null);
    if (kind==="hidden-stop") f.visible(false);
    if (kind==="exit-loss") f.loss(true);
    if (kind.startsWith("late-") || ["badStop","hidden-stop","exit-loss"].includes(kind)) f.quit.send("click");
    if (kind==="late-canvas") f.nodes.canvas = null;
    if (kind==="late-context") f.setContext(null);
    if (kind==="late-loss") f.loss(true);
    if (kind==="late-size") f.canvas.height++;
    f.tick(15);
    expect(f.stopCount()===(kind==="badFile" ? 0 : 3) && !f.scheduled() && !f.listeners(),kind+" cleanup");
    expect(f.receipts.some(row => String(row).includes('"event":"stopped"')),kind+" receipt");
    const ok = kind==="hidden-stop" || kind==="exit-loss";
    expect(f.receipts.some(row => String(row).includes('"ok":'+ok)),kind+" status");
}
console.log("Web shell control flow passed",checks);
