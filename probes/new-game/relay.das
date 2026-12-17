options gen2
require nova_host

// Relay. Two distinct beats no more than three ticks apart make one pair.
// Close two pairs before the clock expires. The first tap opens a new window.
[export]
def step_host_a(var state : HostState; tick : int; clicks : int) : int {
    if (!nova_host_validate_entity(state.worldKey, state.entityHandle)) {
        return -40
    }
    state.tick = tick
    state.events = 0
    state.actionSeq += clicks
    var view = state.reserved % 16
    var start = (state.reserved / 16) % 4096
    var ignored = state.reserved / 65536
    if (view >= 2) {
        return 0
    }
    if (start > 0 && tick - start > 3) {
        start = 0
        view = 0
    }
    if (clicks > 0) {
        ignored += clicks - 1
        if (start == 0) {
            start = tick
            view = 1
        } else {
            state.score += 25
            state.x -= 16
            state.events = 1
            nova_host_emit_score_event(state.worldKey, state.entityHandle, tick, state.score, state.x)
            start = 0
            view = 0
        }
    }
    if (state.score >= 50) {
        view = 2
    }
    if (state.score < 50 && tick >= 48) {
        view = 3
        start = 0
    }
    state.reserved = view + 16 * start + 65536 * ignored
    return 0
}

[export]
def trigger_panic(var state : HostState) : int {
    panic("nova_injected_script_panic")
    return state.score
}
