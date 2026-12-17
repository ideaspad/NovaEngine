options gen2
require nova_host

// Reach the right gate before the clock runs out.
[export]
def step_host_a(var state : HostState; tick : int; clicks : int) : int {
    if (!nova_host_validate_entity(state.worldKey, state.entityHandle)) {
        return -40
    }
    state.tick = tick
    state.events = 0
    for (i in range(clicks)) {
        state.actionSeq += 1
        if (state.reserved == 0) {
            state.score += 10
            state.x += 16
            state.events += 1
            nova_host_emit_score_event(state.worldKey, state.entityHandle, tick, state.score, state.x)
            if (state.x >= 424) {
                state.reserved = 1
            }
        }
    }
    if (tick >= 120 && state.reserved == 0) {
        state.reserved = 2
    }
    return 0
}

[export]
def trigger_panic(var state : HostState) : int {
    panic("nova_injected_script_panic")
    return state.score
}
