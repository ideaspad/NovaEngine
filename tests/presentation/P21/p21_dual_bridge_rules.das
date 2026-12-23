options gen2
require nova_runtime2d

// P21 & TD-017 Unified Dual-Bridge Test Program.
// Compiled and executed identically by BOTH:
//   1. DasScriptHost2D (daScript 0.6.6 interpreter via script_bridge_das.cpp)
//   2. NanoAotScriptHost2D (daScript 0.6.6 Standalone Nano AOT via runtime2d_nano_aot_module.das)

[export]
def on_reset(var world : Runtime2DWorldCtx) {
    let tg = script_type_guid(world)
    write_field_i64(world, tg, 1ul, 42l)
}

[export]
def on_step(var world : Runtime2DWorldCtx) {
    let tick = world_sim_tick(world)
    let tg = script_type_guid(world)

    // Mode 1: TD-017 inbound UI action parity (0, 16, 17, 32, and 33 -> 32+1 drain with CJK args)
    if (tick == 1ul) {
        let count = ui_action_event_count(world)
        var seqSum = 0l
        var idSum = 0l
        var lastArg = ""
        for (i in range(int(count))) {
            let idx = uint(i)
            let seq = ui_action_event_sequence(world, idx)
            let aid = ui_action_event_id(world, idx)
            let win = ui_action_event_window(world, idx)
            let nm = ui_action_event_name(world, idx)
            let src = ui_action_event_source(world, idx)
            let arg = ui_action_event_arg(world, idx)
            if (win != "hud" || nm != "ui_action" || src == "") {
                // Trigger deterministic fault if any field was corrupted
                stage_vfx_event(world, 1ul, 0ul, 0ul, 0.0f, 0.0f, 0.0f, 0.0f, 1u, 0xFFFFFFFFu, 0.0f)
                return
            }
            seqSum += int64(seq)
            idSum += int64(aid)
            lastArg = arg
        }
        stage_ui_bind_i32(world, "td017", "count", int(count))
        stage_ui_bind_i32(world, "td017", "seq_sum", int(seqSum))
        stage_ui_bind_i32(world, "td017", "id_sum", int(idSum))
        stage_ui_bind_text(world, "td017", "last_arg", lastArg)
        return
    }

    // Mode 2: TD-017 out-of-bounds UI event index check
    if (tick == 2ul) {
        let count = ui_action_event_count(world)
        let _bad = ui_action_event_sequence(world, count)
        return
    }

    // Mode 3: V17 Scene 1024 exact pass
    if (tick == 3ul) {
        for (i in range(1024)) {
            queue_set_local_transform_by_uuid(world, 1ul, 1ul, float(i), 0.0f, 0.0f, 1.0f, 1.0f)
        }
        return
    }

    // Mode 4: V17 Scene 1025 fail at opIndex == 1025
    if (tick == 4ul) {
        for (i in range(1025)) {
            queue_set_local_transform_by_uuid(world, 1ul, 1ul, float(i), 0.0f, 0.0f, 1.0f, 1.0f)
        }
        return
    }

    // Mode 5: V17 UI 256 exact pass
    if (tick == 5ul) {
        for (i in range(256)) {
            stage_ui_bind_i32(world, "hud", "slot", i)
        }
        return
    }

    // Mode 6: V17 UI 257 fail at opIndex == 257
    if (tick == 6ul) {
        for (i in range(257)) {
            stage_ui_bind_i32(world, "hud", "slot", i)
        }
        return
    }

    // Mode 7: V17 VFX 64 exact pass (non-zero AssetGUID)
    if (tick == 7ul) {
        for (i in range(64)) {
            pres_effect_play(world, 0x0020000000000001ul, 0u, 0ul, uint(SCRIPT_CLOCK_VISUAL), float(i), 0.0f, 1.0f, 4u)
        }
        return
    }

    // Mode 8: V17 VFX 65 fail at opIndex == 65
    if (tick == 8ul) {
        for (i in range(65)) {
            pres_effect_play(world, 0x0020000000000001ul, 0u, 0ul, uint(SCRIPT_CLOCK_VISUAL), float(i), 0.0f, 1.0f, 4u)
        }
        return
    }

    // Mode 9: V17 Total 2048 mixed-domain exact pass (1024 scene + 256 UI + 64 VFX + 704 field writes = 2048)
    if (tick == 9ul) {
        for (i in range(1024)) {
            queue_set_local_transform_by_uuid(world, 1ul, 1ul, float(i), 0.0f, 0.0f, 1.0f, 1.0f)
        }
        for (i in range(256)) {
            stage_ui_bind_i32(world, "hud", "m", i)
        }
        for (i in range(64)) {
            stage_vfx_event(world, 0x0020000000000001ul, 1ul, 1ul, 0.0f, 0.0f, 1.0f, 0.0f, 1u, 0xFFFFFFFFu, 1.0f)
        }
        for (i in range(704)) {
            write_field_i64(world, tg, 1ul, int64(i))
        }
        return
    }

    // Mode 10: V17 Total 2049 mixed-domain fail at opIndex == 2049 (2048 + 1 camera)
    if (tick == 10ul) {
        for (i in range(1024)) {
            queue_set_local_transform_by_uuid(world, 1ul, 1ul, float(i), 0.0f, 0.0f, 1.0f, 1.0f)
        }
        for (i in range(256)) {
            stage_ui_bind_i32(world, "hud", "m", i)
        }
        for (i in range(64)) {
            stage_vfx_event(world, 0x0020000000000001ul, 1ul, 1ul, 0.0f, 0.0f, 1.0f, 0.0f, 1u, 0xFFFFFFFFu, 1.0f)
        }
        for (i in range(704)) {
            write_field_i64(world, tg, 1ul, int64(i))
        }
        stage_camera_request(world, 10.0f, 20.0f, 1.0f, 0.0f, true, false, false, false)
        return
    }

    // Mode 11: V17 Nano 4x512+1 encoding table overflow (512 spawns + 512 destroys + 512 transforms + 512 props + 1 camera)
    if (tick == 11ul) {
        for (i in range(512)) {
            queue_spawn_entity(world, 2ul, uint64(i + 1), 0ul, 0ul, 1u, 0u, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 8.0f, 8.0f, 10)
        }
        for (i in range(512)) {
            queue_destroy_entity_by_uuid(world, 2ul, uint64(i + 1))
        }
        for (i in range(512)) {
            queue_set_local_transform_by_uuid(world, 1ul, 1ul, float(i), 0.0f, 0.0f, 1.0f, 1.0f)
        }
        for (i in range(512)) {
            queue_set_entity_props_by_uuid(world, 1ul, 1ul, 1u, 0u, 0.0f, 0.0f, 8.0f, 8.0f, 10, 0l, 0l, 0l, 0l)
        }
        stage_camera_request(world, 0.0f, 0.0f, 1.0f, 0.0f, true, false, false, false)
        return
    }

    // Mode 12: First-Error Precedence (2 valid ops, then op #3 scaleX=0.0f -> InvalidArgument, followed by 70 VFX overflow attempts)
    if (tick == 12ul) {
        queue_set_local_transform_by_uuid(world, 1ul, 1ul, 1.0f, 2.0f, 0.0f, 1.0f, 1.0f)
        stage_ui_bind_i32(world, "hud", "pre", 7)
        // Op #3: invalid zero scale!
        let okBad = queue_set_local_transform_by_uuid(world, 1ul, 1ul, 3.0f, 4.0f, 0.0f, 0.0f, 1.0f)
        if (!okBad) {
            // Attempt 70 VFX events to prove tail overflow NEVER overwrites first error at opIndex=3!
            for (i in range(70)) {
                stage_vfx_event(world, 0x0020000000000001ul, 1ul, 1ul, 0.0f, 0.0f, 0.0f, 1.0f, 1u, 0xFFFFFFFFu, 1.0f)
            }
        }
        return
    }

    // Mode 13: All 5 Presentation Families full walkthrough (Create/Assemble, Character/Skill, Property/Draw, Camera/RT/UI, Stop/Recycle)
    if (tick == 13ul) {
        // Family 1: Create & Assemble (V09 high-precision 64-bit GUIDs 0x0020000000000000 & 0x0020000000000001)
        pres_prefab_prewarm(world, 0x0020000000000000ul, 100ul)
        let hero = pres_prefab_instantiate(world, 0x0020000000000001ul, 10ul, 1ul, 0u, 100ul, 64.0f, 32.0f, 1.0f, 1.0f)
        let child = pres_prefab_instantiate(world, 0x0020000000000000ul, 10ul, 2ul, hero, 100ul, 8.0f, 0.0f, 1.0f, 1.0f)
        pres_prefab_patch(world, hero, 11ul, 22ul, 99ul)
        pres_component_add(world, hero, 0x1001ul, 33ul)
        pres_component_enable(world, hero, 33ul, true)
        pres_component_set_parent(world, child, hero, true)
        pres_sprite_bind(world, hero, 33ul, 0x0020000000000001ul, true, false)
        pres_order_set_group(world, hero, 1u, 1u, 5)
        pres_order_insert_at_slot(world, child, hero, 44ul)

        // Family 2: Character & Skill
        pres_spine_play_track(world, hero, 0u, 55ul, false, 0.1f)
        pres_spine_set_skin(world, hero, 66ul)
        let hand = pres_spine_bind_socket(world, hero, 77ul)
        pres_spine_split_slot(world, hero, 88ul, 2)
        let fx = pres_effect_play(world, 0xab00000000000001ul, hand, 77ul, uint(SCRIPT_CLOCK_VISUAL), 0.0f, 0.0f, 1.0f, 8u)
        pres_effect_burst(world, fx, 1u, 4u, 1.0f)
        pres_time_set_rate(world, fx, uint(SCRIPT_CLOCK_VISUAL), 1.5f)
        pres_time_pause(world, fx, uint(SCRIPT_CLOCK_VISUAL), false)
        pres_time_restart(world, fx, uint(SCRIPT_CLOCK_INSTANCE))
        pres_time_subscribe(world, fx, 99ul, 101ul, 1u)

        // Family 3: Property & Draw
        pres_material_set_param(world, hero, 1u, 111ul, 0u, 1.0f, 0.0f, 0.0f, 1.0f)
        pres_material_clear_param(world, hero, 1u, 111ul)
        let tw = pres_tween_sequence(world, hero, 33ul, 111ul, 1.0f, 0.0f, 0.18f, 1u, uint(SCRIPT_CLOCK_VISUAL))
        pres_tween_control(world, tw, 1u, uint(SCRIPT_TWEEN_SEEK), 0.04f)
        pres_geometry_set_points(world, hero, 33ul, 8u, 4.0f)
        pres_geometry_attach_endpoints(world, hero, 33ul, hand, child)
        pres_draw_begin(world, 1u, 10)
        pres_draw_sector(world, 64.0f, 32.0f, 48.0f, 0.0f, 1.57f, 0x80FF00FFu, 16u)
        pres_draw_polyline(world, 0.0f, 0.0f, 64.0f, 32.0f, 2.0f, 0xFFFFFFFFu)
        pres_draw_end(world)
        pres_mask_push(world, 1u, hero, 2.0f, false)
        pres_mask_bind(world, hero, 0x0020000000000001ul)
        pres_mask_pop(world, 1u)
        pres_quality_request_tier(world, 2u)

        // Family 4: Camera, RT & UI
        pres_camera_follow(world, 1u, hero, 0.2f)
        pres_camera_shake(world, 1u, 4.0f, 0.15f)
        pres_camera_parallax(world, 2u, 1u, 0.25f, 0.25f)
        let rt = pres_target_create(world, 256u, 128u, 0u, 200ul)
        pres_target_route(world, 2u, hero, rt)
        pres_target_read_async(world, rt, 501ul)
        pres_ui_bind_image(world, 300ul, 400ul, rt, 1u)
        pres_ui_bind_visual(world, 300ul, 401ul, hero, 1u)
        pres_ui_unbind(world, 300ul, 401ul, 1u)

        // Family 5: Stop & Recycle
        pres_effect_detach(world, fx, 1u, true)
        pres_effect_stop_emission(world, fx, 1u, true)
        pres_effect_release(world, fx, 1u)
        pres_geometry_stop_sampling(world, hero, 33ul, true)
        pres_component_remove(world, hero, 33ul)
        pres_target_release(world, rt, 1u)
        pres_scope_retire(world, 200ul, 1u)
        return
    }

    // Mode 14: Zero AssetGUID rejection at opIndex=1
    if (tick == 14ul) {
        pres_effect_play(world, 0ul, 0u, 0ul, uint(SCRIPT_CLOCK_VISUAL), 0.0f, 0.0f, 1.0f, 1u)
        return
    }

    // Mode 15: Forward LocalRef rejection at opIndex=1
    if (tick == 15ul) {
        pres_component_enable(world, 99u, 33ul, true)
        return
    }

    // Mode 16: FixedUpdate clock write rejection at opIndex=1
    if (tick == 16ul) {
        pres_time_set_rate(world, 0u, uint(SCRIPT_CLOCK_FIXED), 0.5f)
        return
    }

    // Mode 17: Persistent fields 16 overwrite + 17th overflow without truncation
    if (tick == 17ul) {
        // Field 1ul was committed by on_reset; writing 1..16 fills all 16 distinct slots.
        for (i in range(16)) {
            write_field_i64(world, tg, uint64(1 + i), int64(i * 10))
        }
        // Overwrite existing 16th field (id 16) -> MUST SUCCEED (op #17)
        let overwriteOk = write_field_i64(world, tg, 16ul, 999l)
        if (!overwriteOk) {
            return
        }
        // 17th distinct field (id 17) -> MUST FAIL OutOfCapacity at opIndex == 18
        write_field_i64(world, tg, 17ul, 777l)
        return
    }

    // Mode 18: Clean recovery step after errors
    if (tick == 18ul) {
        let gen = world_program_generation(world)
        stage_ui_bind_i32(world, "recovery", "gen", int(gen))
        return
    }

    // Mode 19: PresDrawSector NaN angleRad (packed in valueBits) must reject identically in-script
    if (tick == 19ul) {
        var z = 0.0f
        let nanVal = z / z
        let ok = pres_draw_sector(world, 0.0f, 0.0f, 10.0f, 0.0f, nanVal, 0xFFFFFFFFu, 16u)
        if (ok || !has_error_latch(world) || first_error_op_index(world) != 1u) {
            // Divergence sentinel: force unmistakable InvalidState
            pres_time_set_rate(world, 0u, uint(SCRIPT_CLOCK_FIXED), 1.0f)
        }
        return
    }

    // Mode 20: PresDrawPolyline NaN y1 (packed in valueBits) must reject identically in-script
    if (tick == 20ul) {
        var z = 0.0f
        let nanVal = z / z
        let ok = pres_draw_polyline(world, 0.0f, 0.0f, 5.0f, nanVal, 2.0f, 0xFFFFFFFFu)
        if (ok || !has_error_latch(world) || first_error_op_index(world) != 1u) {
            pres_time_set_rate(world, 0u, uint(SCRIPT_CLOCK_FIXED), 1.0f)
        }
        return
    }

    // Mode 21: Presentation op cap exact 256 pass
    if (tick == 21ul) {
        for (i in range(256)) {
            if (!pres_prefab_prewarm(world, 0x0010000000000001ul, uint64(i + 1))) {
                return
            }
        }
        return
    }

    // Mode 22: Presentation op cap 257 reject identically in-script at opIndex == 257
    if (tick == 22ul) {
        for (i in range(256)) {
            if (!pres_prefab_prewarm(world, 0x0010000000000001ul, uint64(i + 1))) {
                return
            }
        }
        let ok257 = pres_prefab_prewarm(world, 0x0010000000000001ul, 999ul)
        if (ok257 || !has_error_latch(world) || first_error_op_index(world) != 257u) {
            pres_time_set_rate(world, 0u, uint(SCRIPT_CLOCK_FIXED), 1.0f)
        }
        return
    }

    // Mode 23: In-script VFX 65th pres_effect_play must immediately return 0u & latch opIndex == 65
    if (tick == 23ul) {
        for (i in range(64)) {
            let refId = pres_effect_play(world, 0x0020000000000001ul, 0u, 0ul, uint(SCRIPT_CLOCK_VISUAL), float(i), 0.0f, 1.0f, 1u)
            if (refId == 0u || has_error_latch(world)) {
                return
            }
        }
        let ref65 = pres_effect_play(world, 0x0020000000000001ul, 0u, 0ul, uint(SCRIPT_CLOCK_VISUAL), 64.0f, 0.0f, 1.0f, 1u)
        if (ref65 != 0u || !has_error_latch(world) || first_error_op_index(world) != 65u) {
            // Divergence sentinel: if in-script latch was missing, emit invalid arg to flip error code
            pres_effect_play(world, 0ul, 0u, 0ul, uint(SCRIPT_CLOCK_VISUAL), 0.0f, 0.0f, 1.0f, 1u)
        }
        return
    }

    // Mode 24: Mixed core+presentation UI domain cap (200 stage_ui_bind + 56 pres_ui_bind_image = 256, 257th fails in-script)
    if (tick == 24ul) {
        let rt = pres_target_create(world, 64u, 64u, 1u, 700ul)
        if (rt == 0u) {
            return
        }
        for (i in range(200)) {
            if (!stage_ui_bind_i32(world, "hud", "mix", i)) {
                return
            }
        }
        for (i in range(56)) {
            if (!pres_ui_bind_image(world, 10ul, uint64(i + 1), rt, 1u)) {
                return
            }
        }
        // Op #258 overall (1 target + 200 ui_bind + 56 ui_bind_image + this 257th UI op) -> OutOfCapacity at opIndex == 258
        let ok257 = pres_ui_bind_image(world, 10ul, 999ul, rt, 1u)
        if (ok257 || !has_error_latch(world) || first_error_op_index(world) != 258u) {
            pres_time_set_rate(world, 0u, uint(SCRIPT_CLOCK_FIXED), 1.0f)
        }
        return
    }

    // Mode 25: TD-027 Dual-bridge 64-slot receipt snapshot inspection & same-step ack parity
    if (tick == 25ul) {
        let pubStatus = pres_receipt_status(world, 101ul)
        let pubErr = pres_receipt_error(world, 101ul)
        let pubHandle = pres_receipt_handle(world, 101ul)
        let pubPlayGen = pres_receipt_play_gen(world, 101ul)

        let failStatus = pres_receipt_status(world, 102ul)
        let failErr = pres_receipt_error(world, 102ul)
        let failHandle = pres_receipt_handle(world, 102ul)
        let failPlayGen = pres_receipt_play_gen(world, 102ul)

        let staleStatus = pres_receipt_status(world, 103ul)
        let staleErr = pres_receipt_error(world, 103ul)
        let staleHandle = pres_receipt_handle(world, 103ul)
        let stalePlayGen = pres_receipt_play_gen(world, 103ul)

        // Verify 64-slot snapshot coverage at #32 (132), #33 (133), and #64 (164)
        let s32Status = pres_receipt_status(world, 132ul)
        let s33Status = pres_receipt_status(world, 133ul)
        let s64Status = pres_receipt_status(world, 164ul)
        let s64Handle = pres_receipt_handle(world, 164ul)
        let s64PlayGen = pres_receipt_play_gen(world, 164ul)

        // Missing receipt must return 0 / false
        let missStatus = pres_receipt_status(world, 999ul)
        let missAck = pres_receipt_ack(world, 999ul)

        // Acknowledge #1 (101), #2 (102), and #64 (164); verify same-step status==0 & duplicate ack==false
        let ack101First = pres_receipt_ack(world, 101ul)
        let status101After = pres_receipt_status(world, 101ul)
        let handle101After = pres_receipt_handle(world, 101ul)
        let playGen101After = pres_receipt_play_gen(world, 101ul)
        let ack101Dup = pres_receipt_ack(world, 101ul)

        let ack102First = pres_receipt_ack(world, 102ul)
        let status102After = pres_receipt_status(world, 102ul)
        let err102After = pres_receipt_error(world, 102ul)
        let ack102Dup = pres_receipt_ack(world, 102ul)

        let ack164First = pres_receipt_ack(world, 164ul)
        let status164After = pres_receipt_status(world, 164ul)
        let ack164Dup = pres_receipt_ack(world, 164ul)

        // Unacked receipt #3 (103) must remain readable
        let staleAfter = pres_receipt_status(world, 103ul)

        let constOk = (pubStatus == SCRIPT_RECEIPT_PUBLISHED && failStatus == SCRIPT_RECEIPT_FAILED &&
                       staleStatus == SCRIPT_RECEIPT_STALE && s32Status == SCRIPT_RECEIPT_READY &&
                       s33Status == SCRIPT_RECEIPT_READY && s64Status == SCRIPT_RECEIPT_PUBLISHED &&
                       missStatus == SCRIPT_RECEIPT_NONE && status101After == SCRIPT_RECEIPT_NONE &&
                       status102After == SCRIPT_RECEIPT_NONE && status164After == SCRIPT_RECEIPT_NONE &&
                       staleAfter == SCRIPT_RECEIPT_STALE) ? 1 : 0
        let postAckOk = (ack101First && !ack101Dup && handle101After == 0ul && playGen101After == 0u &&
                         ack102First && !ack102Dup && err102After == 0u &&
                         ack164First && !ack164Dup && !missAck &&
                         failHandle == 0ul && failPlayGen == 0u &&
                         staleHandle == 0ul && stalePlayGen == 0u) ? 1 : 0

        stage_ui_bind_i32(world, "td027", "pub_status", pubStatus)
        stage_ui_bind_i32(world, "td027", "pub_err", int(pubErr))
        stage_ui_bind_i32(world, "td027", "pub_handle", int(pubHandle))
        stage_ui_bind_i32(world, "td027", "pub_play_gen", int(pubPlayGen))
        stage_ui_bind_i32(world, "td027", "fail_status", failStatus)
        stage_ui_bind_i32(world, "td027", "fail_err", int(failErr))
        stage_ui_bind_i32(world, "td027", "stale_status", staleStatus)
        stage_ui_bind_i32(world, "td027", "stale_err", int(staleErr))
        stage_ui_bind_i32(world, "td027", "s33_status", s33Status)
        stage_ui_bind_i32(world, "td027", "s64_status", s64Status)
        stage_ui_bind_i32(world, "td027", "s64_handle", int(s64Handle))
        stage_ui_bind_i32(world, "td027", "s64_play_gen", int(s64PlayGen))
        stage_ui_bind_i32(world, "td027", "const_ok", constOk)
        stage_ui_bind_i32(world, "td027", "post_ack_ok", postAckOk)
        return
    }

    // A previously published Tween is controlled without creating a local ref.
    // Repeating this after ack must reject the missing receipt.
    if (tick == 26ul || tick == 27ul) {
        let handle = pres_receipt_handle(world, 201ul)
        let gen = pres_receipt_play_gen(world, 201ul)
        if (pres_tween_control_handle(world, handle, gen, uint(SCRIPT_TWEEN_SEEK), 0.5f)) {
            pres_receipt_ack(world, 201ul)
        }
        return
    }
    if (tick == 28ul) {
        pres_tween_control_handle(world, 4294967297ul, 7u, 1u, 0.0f)
        return
    }
    if (tick == 29ul) {
        pres_tween_control_handle(world, 42ul, 0u, 1u, 0.0f)
        return
    }
    if (tick == 30ul) {
        pres_tween_control_handle(world, 42ul, 7u, 4u, 0.0f)
        return
    }
    if (tick == 31ul) {
        pres_tween_control_handle(world, 42ul, 7u, 1u, -1.0f)
        return
    }
    if (tick == 32ul) {
        pres_tween_control_handle(world, 4294967295ul, 7u, 1u, 0.0f)
        return
    }
    if (tick == 33ul || tick == 34ul || tick == 35ul) {
        let handle = pres_receipt_handle(world, 202ul)
        let gen = pres_receipt_play_gen(world, 202ul)
        if (tick == 33ul) {
            pres_effect_stop_emission_handle(world, handle, gen, true)
            return
        }
        if (pres_effect_release_handle(world, handle, gen)) {
            pres_receipt_ack(world, 202ul)
        }
        return
    }
    if (tick == 36ul) {
        pres_effect_stop_emission_handle(world, 4294967295ul, 9u, true)
        return
    }
    if (tick == 37ul) {
        pres_effect_release_handle(world, 4294967297ul, 9u)
        return
    }
    if (tick == 38ul) {
        pres_effect_stop_emission_handle(world, 27ul, 0u, true)
        return
    }
    if (tick == 39ul) {
        pres_effect_release_handle(world, 27ul, 0u)
        return
    }
    // Use the same two high-precision keys before and after the host resolves
    // the window. NotFound (2) and DuplicateKey (23) are separate receipts.
    if (tick == 40ul || tick == 41ul || tick == 42ul) {
        if (tick != 40ul) {
            let id = 300ul + tick - 40ul
            let expected = tick == 41ul ? 2u : 23u
            if (pres_receipt_error(world, id) != expected || !pres_receipt_ack(world, id)) {
                return
            }
        }
        let visual = pres_prefab_instantiate(world, 0x0020000000000001ul, 10ul, 1ul, 0u, 100ul, 64.0f, 32.0f, 1.0f, 1.0f)
        pres_ui_bind_declared_visual(world, 0x0020000000000001ul, 0x0020000000000003ul, visual)
        return
    }
    if (tick == 43ul) {
        pres_ui_unbind_declared(world, 0x0020000000000001ul, 0x0020000000000003ul)
        return
    }
    if (tick == 44ul) {
        pres_ui_bind_declared_visual(world, 10ul, 11ul, 1u)
        return
    }
    if (tick == 45ul) {
        pres_ui_unbind_declared(world, 0ul, 11ul)
        return
    }
    if (tick == 46ul) {
        pres_ui_unbind_declared(world, 10ul, 0ul)
        return
    }
    if (tick == 47ul) {
        pres_ui_unbind(world, 10ul, 11ul, 0u)
        return
    }
}
