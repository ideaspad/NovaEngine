import {dotnet} from "./_framework/dotnet.js";

export async function load(canvas) {
    const runtime = await dotnet.withModuleConfig({canvas}).create();
    const name = runtime.getConfig().mainAssemblyName;
    const status = await runtime.runMain(name, []);
    if (status !== 0) throw new Error("Browser runtime setup failed (" + status + ")");
    const api = (await runtime.getAssemblyExports(name)).Nova.Web.Browser;
    return {
        language: "managed",
        profile: "@NOVA_PROFILE@",
        FS: runtime.Module.FS,
        Start: api.Start,
        State: api.State,
        Input: api.Input,
        Tick: api.Tick,
        Stop: api.Stop
    };
}
