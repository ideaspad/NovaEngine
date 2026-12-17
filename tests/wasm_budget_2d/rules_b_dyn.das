options gen2
require nova_budget_host

// Tier B independent dynamic .nvprog Rule B (+17 base score, +25 combo boost, faster world).
// Swapped into the sealed Tier B WASM shell at runtime WITHOUT recompiling WASM!

def next_rng(var st : WorldState) : uint {
    st.rngState = st.rngState * 6364136223846793005ul + 1442695040888963407ul
    return uint((st.rngState >> 32ul) & 0xfffffffful)
}

def clamp_i32(v : int; lo : int; hi : int) : int {
    if (v < lo) {
        return lo
    }
    if (v > hi) {
        return hi
    }
    return v
}

[export]
def init_world(var st : WorldState; seed : uint64; worldKey : uint64; levelId : uint) : int {
    st.worldKey = worldKey
    st.rngState = seed ^ 0x55AA55AA11223344ul
    st.levelId = levelId + 100u
    st.tick = 0u
    st.score = 0
    st.scoreDelta = 17
    st.playerX = 160
    st.playerY = 120
    st.playerVx = 0
    st.playerVy = 0
    st.boostClicks = 0u
    st.actionCount = 0u
    st.lastBoostTick = -1
    st.ruleId = 2u
    st.coinsCollected = 0u
    st.gameOver = 0u
    st.eventCount = 0u

    // 3 High-value Coins (0..2) and 5 Fast Hazards (3..7)
    for (i in range(3)) {
        let rx = int(next_rng(st) % 220u) + 50
        let ry = int(next_rng(st) % 120u) + 40
        let cx = i == 0 ? 196 : rx
        let cy = i == 0 ? 120 : ry
        nova_write_entity(st, i, cx, cy, (i % 2 == 0) ? 2 : -2, 1, 1, 1, 14, 17)
    }
    for (i in range(5)) {
        let idx = i + 3
        let hx = int(next_rng(st) % 240u) + 40
        let hy = int(next_rng(st) % 140u) + 30
        let vx = (i % 2 == 0) ? -5 : 5
        let vy = (i < 3) ? 3 : -3
        nova_write_entity(st, idx, hx, hy, vx, vy, 2, 1, 11, 0)
    }
    st.activeObjects = 8u
    st.stateChecksum = nova_compute_world_checksum(st)
    return 0
}

[export]
def step_world(var st : WorldState; moveDir : int; moveY : int; actionPressed : int; boostClicked : int) : int {
    st.tick += 1u
    st.ruleId = 2u
    st.scoreDelta = 17

    // Rule B: faster player movement (+12 X, +8 Y)
    let dx = clamp_i32(moveDir, -1, 1) * 12
    let dy = clamp_i32(moveY, -1, 1) * 8
    st.playerVx = dx
    st.playerVy = dy
    st.playerX = clamp_i32(st.playerX + dx, 16, 304)
    st.playerY = clamp_i32(st.playerY + dy, 16, 184)

    if (actionPressed != 0 && st.gameOver == 0u) {
        st.actionCount += 1u
        st.score += 17
        st.eventCount += 1u
        nova_emit_score_event(st.worldKey, st.ruleId, int(st.tick), st.score, st.playerX)
    }

    let curTick = int(st.tick)
    if (boostClicked != 0 && st.lastBoostTick != curTick && st.gameOver == 0u) {
        let comboBonus = st.boostClicks >= 1u ? 8 : 0
        st.lastBoostTick = curTick
        st.boostClicks += 1u
        st.score += 17 + comboBonus
        st.eventCount += 1u
        nova_emit_score_event(st.worldKey, st.ruleId, int(st.tick), st.score, st.playerX)
    }

    var liveCount = 0u
    for (i in range(8)) {
        let active = nova_read_entity_field(st, i, 5)
        if (active == 0) {
            continue
        }
        var vx = nova_read_entity_field(st, i, 2)
        var vy = nova_read_entity_field(st, i, 3)
        var nx = nova_read_entity_field(st, i, 0) + vx
        var ny = nova_read_entity_field(st, i, 1) + vy
        let kind = nova_read_entity_field(st, i, 4)
        let radius = nova_read_entity_field(st, i, 6)
        let val = nova_read_entity_field(st, i, 7)

        if (nx < 16 || nx > 304) {
            vx = -vx
            nx = clamp_i32(nx, 16, 304)
        }
        if (ny < 16 || ny > 184) {
            vy = -vy
            ny = clamp_i32(ny, 16, 184)
        }

        if (kind == 1) {
            let ex = nx - st.playerX
            let ey = ny - st.playerY
            let ax = ex < 0 ? -ex : ex
            let ay = ey < 0 ? -ey : ey
            if (ax <= 20 && ay <= 20) {
                st.coinsCollected += 1u
                st.score += 17
                st.eventCount += 1u
                nova_emit_score_event(st.worldKey, st.ruleId, int(st.tick), st.score, st.playerX)
                nx = int(next_rng(st) % 220u) + 50
                ny = int(next_rng(st) % 120u) + 40
            }
        }
        nova_write_entity(st, i, nx, ny, vx, vy, kind, active, radius, val)
        liveCount += 1u
    }

    st.activeObjects = liveCount
    st.stateChecksum = nova_compute_world_checksum(st)
    return 0
}

[export]
def trigger_panic(var st : WorldState) : int {
    panic("nova_budget_nvprog_b_injected_panic")
    return st.score
}
