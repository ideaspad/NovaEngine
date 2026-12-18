options gen2
require nova_runtime2d

[export]
def on_step(var world : Runtime2DWorldCtx) {
    let typeGuid = script_type_guid(world)
    var score = read_field_i64(world, typeGuid, 7ul, 0l)
    for (i in range(int(ui_action_event_count(world)))) {
        if (ui_action_event_name(world, uint(i)) == "hit") {
            score += 10l
        }
    }
    write_field_i64(world, typeGuid, 7ul, score)
    stage_ui_bind_i32(world, "hud", "score", int(score))
}
