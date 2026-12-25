options gen2
require nova_runtime2d

// P0 HUD & Unified IScriptWorldContext Reference Fixture (G14 / WP-12).
// Exercises all 5 core primitive groups identically across Interpreter and NanoAOT:
//   1. StepInfo, Actions, Pointers, UI Action Events & Candidate PCG32 RNG
//   2. Scene & Entities (UUID spawn, parent hierarchy, local transform w/ radians rotation, props)
//   3. Presentation & Feedback (Sprite + SDF rounded rect, blend/sampler modes, camera, VFX)
//   4. Persistent Instance Fields & UI DataModel / WindowStack / Locale requests
//   5. Level & Lifecycle requests (level switch, restart, pause)

[export]
def on_reset(var world : Runtime2DWorldCtx) {
    let typeGuid = script_type_guid(world)
    write_field_i64(world, typeGuid, 1ul, 0l)    // score
    write_field_i64(world, typeGuid, 2ul, 1l)    // wave
    write_field_bool(world, typeGuid, 3ul, true) // alive

    // Spawn player hero (UUID 1:1) and orbiting child badge (UUID 1:2) in the same batch.
    queue_spawn_entity(world, 1ul, 1ul, 0ul, 0ul, 1u, 1u, 320.0f, 192.0f, 0.0f, 1.0f, 1.0f, 28.0f, 28.0f, 100)
    queue_spawn_entity(world, 1ul, 2ul, 1ul, 1ul, 2u, 2u, 24.0f, 0.0f, 0.5f, 0.75f, 0.75f, 12.0f, 12.0f, 1)

    stage_sprite_visual_by_uuid(world, 1ul, 1ul, 0ul, 0u, 0xFF38BDF8u,
                                SCRIPT_SHAPE_SPRITE, SCRIPT_BLEND_ALPHA, SCRIPT_SAMPLER_LINEAR,
                                0.0f, 0u, 1.0f, 0, true)
    stage_sprite_visual_by_uuid(world, 1ul, 2ul, 0ul, 0u, 0xFFFDE047u,
                                SCRIPT_SHAPE_SDF_RECT, SCRIPT_BLEND_ADDITIVE, SCRIPT_SAMPLER_NEAREST,
                                4.0f, 0u, 2.0f, 1, true)
    stage_camera_request(world, 320.0f, 192.0f, 1.0f, 0.0f, true, true, true, true)
    stage_ui_bind_text(world, "hud", "title_text", "Nova2D P0 HUD")
    stage_ui_bind_text(world, "hud", "level_text", "1")
    stage_ui_bind_i32(world, "hud", "score_text", 0)
    stage_ui_bind_text(world, "hud", "action_label", "Action")
    stage_ui_bind_text(world, "hud", "locale_label", "Language")
    stage_ui_bind_text(world, "hud", "restart_label", "Restart")
    stage_ui_bind_text(world, "hud", "status_text", "READY")
}

[export]
def on_step(var world : Runtime2DWorldCtx) {
    let typeGuid = script_type_guid(world)
    let dt = float(world_fixed_dt(world))
    let tick = world_sim_tick(world)

    // Group 1: Read movement action & candidate RNG.
    let mx = read_action_x(world, 1ul)
    let my = read_action_y(world, 1ul)
    let rng = next_random_u32(world)

    // Group 2 & 3: Move & rotate player hero (radians).
    let heroIdx = find_entity_index_by_uuid(world, 1ul, 1ul)
    if (heroIdx >= 0) {
        let nx = entity_local_x(world, uint(heroIdx)) + mx * 160.0f * dt
        let ny = entity_local_y(world, uint(heroIdx)) + my * 160.0f * dt
        let rot = entity_local_rotation(world, uint(heroIdx)) + 1.5f * dt
        queue_set_local_transform_by_uuid(world, 1ul, 1ul, nx, ny, rot, 1.0f, 1.0f)
        queue_set_entity_props_by_uuid(world, 1ul, 1ul, 1u, 1u, mx * 160.0f, my * 160.0f,
                                       28.0f, 28.0f, entity_hp(world, uint(heroIdx)),
                                       int64(tick), int64(rng & 0xFFFFu), 0l, 0l)
        stage_camera_request(world, nx, ny, 1.0f, 0.0f, true, false, false, false)
    }

    // Group 4 & 5: Handle UI action events & persistent score field.
    var score = read_field_i64(world, typeGuid, 1ul, 0l)
    let evCount = ui_action_event_count(world)
    for (i in range(int(evCount))) {
        let name = ui_action_event_name(world, uint(i))
        if (name == "ui_action") {
            score += 10l
            stage_vfx_event(world, 0ul, 1ul, 1ul, 320.0f, 192.0f, 0.0f, -1.0f, 8u, 0xFFFDE047u, 1.0f)
        } elif (name == "ui_locale") {
            let cur = active_locale_tag(world)
            stage_locale_switch(world, cur == "zh-Hans" ? "en-US" : "zh-Hans")
        } elif (name == "ui_pause") {
            request_set_paused(world, true)
            stage_ui_push_window(world, SCRIPT_UI_LAYER_MODAL, "pause_menu", "default_hud.rml",
                                 "default_hud.rcss", "resume_btn", "pause_backdrop", true, false)
        } elif (name == "ui_next_level") {
            request_level_switch(world, world_level_id(world) + 1u, "sector_02")
        } elif (name == "ui_restart") {
            request_restart(world)
        }
    }
    write_field_i64(world, typeGuid, 1ul, score)
    stage_ui_bind_i32(world, "hud", "score_text", int(score))
}
