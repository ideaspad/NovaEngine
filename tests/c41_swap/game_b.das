options gen2
require nova_host

// Game B ("Recoil Charge") for sealed C41 hot-swap verification.
// Uses only HostState fields 0..5 (tick, score, x, y, actionSeq, events) for
// externally observable state so sealed C41.wasm needs zero modifications.
//
// Rules (distinct from Game A's +10 score, +16 x, y=640, 1 event/click):
//   - Base click (no active combo window): +25 score, x -= 24, y += 20, 1 event.
//   - Combo click (within 1..2 ticks of previous click): +50 score, x -= 24, y += 20, 2 events.
//   - Same-tick multi-click burst (clicks >= 2): +15 extra burst bonus.
//   - Idle tick after combo window expires (>2 ticks): window resets, y recovers -8 toward 640.
[export]
def step_host_a(var state : HostState; tick : int; clicks : int) : int {
    if (!nova_host_validate_entity(state.worldKey, state.entityHandle)) {
        state.lastError = -40
        return -40
    }
    state.tick = tick
    state.events = 0
    if (clicks > 0) {
        state.actionSeq += clicks
        let isCombo = (state.reserved > 0) && ((tick - state.reserved) <= 2)
        let baseGain = isCombo ? 50 : 25
        let burstBonus = (clicks >= 2) ? 15 : 0
        state.score += baseGain + burstBonus
        state.x -= 24
        if (state.x < 120) {
            state.x = 120
        }
        state.y += 20
        if (state.y > 960) {
            state.y = 960
        }
        state.events = 1
        nova_host_emit_score_event(state.worldKey, state.entityHandle, tick, state.score, state.x)
        if (isCombo) {
            state.events = 2
            nova_host_emit_score_event(state.worldKey, state.entityHandle, tick, state.score, state.x)
        }
        state.reserved = tick
    } else {
        if (state.reserved > 0 && (tick - state.reserved) > 2) {
            state.reserved = 0
            if (state.y > 640) {
                state.y -= 8
                if (state.y < 640) {
                    state.y = 640
                }
            }
        }
    }
    state.lastError = 0
    return 0
}

[export]
def trigger_panic(var state : HostState) : int {
    panic("nova_c41_game_b_injected_panic")
    return state.score
}
