import { dotnet } from "./_framework/dotnet.js";

const runtime = await dotnet.create();
const assembly = runtime.getConfig().mainAssemblyName;
if (await runtime.runMain(assembly, []) !== 0) throw new Error("browser-wasm entry failed");
const api = (await runtime.getAssemblyExports(assembly)).Nova.Web.Browser;
for (const [mode, expected] of [[0, 0], [1, 4], [0, 0], [2, 12], [0, 0], [3, 14], [0, 0], [4, 14], [0, 0]]) {
    if (typeof requestAnimationFrame === "function") await new Promise(requestAnimationFrame);
    const code = api.Frame(mode);
    console.log("RESULT mode=" + mode + " code=" + code);
    if (code !== expected) throw new Error("mode " + mode + " expected " + expected + ", got " + code);
}
console.log("NovaWebPreflight OK");
