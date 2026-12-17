options gen2
require nova_runtime2d

[export]
def on_reset(var ctx : Runtime2DStepCtx) {
    if (level_id(ctx) == 900) {
        // Reset overflow: write 17 distinct keys -> fieldCount sentinel 17u.
        for (i in range(17)) {
            set_field(ctx, int64(i + 1), int64(i * 10))
        }
        return
    }
    if (level_id(ctx) == 901) {
        // REC-02: write fields then panic -> host must discard candidate and preserve old state.
        set_field(ctx, 1l, -777l)
        set_field(ctx, 2l, -888l)
        panic("nano_rec02_reset_boom")
    }
    set_field(ctx, 1l, 42l)
}

[export]
def on_step(var ctx : Runtime2DStepCtx) {
    let tick = sim_tick(ctx)
    if (tick == 1l) {
        for (i in range(16)) {
            set_field(ctx, int64(i + 1), int64(100 + i + 1))
        }
        add_score(ctx, 16)
    } elif (tick == 2l) {
        // Full 16/16: overwrite existing 16th and 1st keys succeeds.
        set_field(ctx, 16l, 916l)
        set_field(ctx, 1l, 901l)
        add_score(ctx, 2)
    } elif (tick == 3l) {
        // Same step: mutate old key + add_score + request_next_level + 17th NEW key -> sentinel 17u!
        set_field(ctx, 1l, -999l)
        add_score(ctx, 500)
        add_progress(ctx, 99)
        request_next_level(ctx)
        set_status(ctx, "nano_must_discard")
        set_field(ctx, 17l, 1700l)
    } elif (tick == 4l) {
        // Recovery step: overwrite existing key 1 cleanly once.
        let v = get_field(ctx, 1l, 0l)
        set_field(ctx, 1l, v + 1l)
        add_score(ctx, 5)
    } elif (tick == 5l) {
        // Post-REC-02 / post-TryReload rejection continuation check.
        let v = get_field(ctx, 1l, 0l)
        set_field(ctx, 1l, v + 10l)
        add_score(ctx, 3)
    }
}
