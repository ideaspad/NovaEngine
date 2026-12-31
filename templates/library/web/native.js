import createNova from "./nova.js";

export async function load(canvas) {
    const app = await createNova({canvas});
    return {
        language: "native",
        profile: "@NOVA_PROFILE@",
        demandBySlot: "@NOVA_WEB_DEMAND_BY_SLOT@",
        FS: app.FS,
        Start: (width, height) => app._NovaWebStart(0, width, height),
        State: app._NovaWebState,
        Input: app._NovaWebInput,
        Tick: app._NovaWebTick,
        Stop: app._NovaWebStop
    };
}
