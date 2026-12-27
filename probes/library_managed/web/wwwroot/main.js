const output = document.getElementById("output");
const started = performance.now();
const nextFrame = () => new Promise(resolve => requestAnimationFrame(resolve));
const report = { browser: navigator.userAgent, frames: [], results: [], diagnostics: [], ok: false };

function check(condition, message) {
    if (!condition) throw new Error(message);
}

async function run() {
    const { dotnet } = await import("./_framework/dotnet.js");
    const runtime = await dotnet.withModuleConfig({
        printErr: message => report.diagnostics.push(String(message)),
        print: message => report.diagnostics.push(String(message))
    }).create();
    const assembly = runtime.getConfig().mainAssemblyName;
    check(await runtime.runMain(assembly, []) === 0, "Expected a WASM32 browser entry");
    const entry = (await runtime.getAssemblyExports(assembly)).Nova.Probe.BrowserEntry;
    report.startupMs = performance.now() - started;

    report.frames.push(await nextFrame());
    report.results.push(entry.Frame());
    const old = runtime.localHeapViewU8();
    report.before = old.byteLength;
    const address = entry.Grow(report.before);
    check(address > 0, "Failed to allocate a growth probe");
    try {
        const live = runtime.localHeapViewU8();
        report.after = live.byteLength;
        report.detached = old.byteLength === 0 && live.buffer !== old.buffer;
        check(report.detached && report.after > report.before, "Expected detached WASM view");
        check(live[address] === 0xa5, "Missing canary in the new view");
        live[address] = 0x5a;
    } finally {
        report.readback = entry.Release();
    }
    check(report.readback === 0x5a, "Managed code did not see the fresh view");
    report.frames.push(await nextFrame());
    check(report.frames[1] > report.frames[0], "Missing second animation frame");
    report.results.push(entry.Frame());
    check(report.results.every(result => result.includes("V04 OK") && !result.startsWith("failed")),
        "Managed transport failed");
    report.ok = true;
}

// Mono fatal errors can bypass the managed exception handler and the print hooks.
const previousError = console.error;
console.error = (...parts) => {
    report.diagnostics.push(parts.map(String).join(" "));
    previousError.apply(console, parts);
};
try {
    await run();
} catch (error) {
    report.error = String(error?.stack || error?.message || error);
    report.kind = error?.constructor?.name;
} finally {
    console.error = previousError;
}
output.textContent = JSON.stringify(report, null, 2);
if (location.hash.length > 1) {
    await fetch("/result/" + location.hash.slice(1), {
        method: "POST", headers: { "Content-Type": "application/json" }, body: output.textContent
    });
}
