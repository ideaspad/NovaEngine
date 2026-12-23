options gen2
require nova_runtime2d

[export]
def on_reset(var world : Runtime2DWorldCtx) {
    let tick = world_sim_tick(world)
}

[export]
def on_step(var world : Runtime2DWorldCtx) {
    let tick = world_sim_tick(world)
    if (tick == 1ul) {
        let actor = pres_prefab_instantiate(world, 0x23ul, 5ul, 99ul, 0u, 1ul, 200.0f, 64.0f, 1.0f, 1.0f)
        pres_spine_play_track(world, actor, 0u, 99ul, false, 0.0f)
        pres_spine_play_track(world, actor, 0u, 4ul, true, 0.0f)
        pres_spine_set_skin(world, actor, 1ul)
        let hand = pres_spine_bind_socket(world, actor, 2ul)
        pres_spine_split_slot(world, actor, 30ul, 1)
    } elif (tick == 2ul) {
        if (pres_receipt_status(world, 1ul) == 7 && pres_receipt_status(world, 2ul) == 4 &&
            pres_receipt_status(world, 3ul) == 7 && pres_receipt_status(world, 4ul) == 7 &&
            pres_receipt_status(world, 5ul) == 7 && pres_receipt_status(world, 6ul) == 7) {
            for (i in range(6)) {
                pres_receipt_ack(world, uint64(i + 1))
            }
        }
    }
}
