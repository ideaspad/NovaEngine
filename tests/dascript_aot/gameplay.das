options gen2
options stack = 65536

// Deterministic 2D Arena Gameplay Simulation for E02 Interpreter vs Standalone AOT Equivalence.
// Runs byte-for-byte identically in daScript 0.6.6 Interpreter (libDaScript) and Standalone AOT (libDaScriptNano).

struct EnemyState {
    x : int
    y : int
    vx : int
    vy : int
    hp : int
    alive : int
    kind : int
    respawnTimer : int
}

struct CoinState {
    x : int
    y : int
    active : int
    value : int
}

struct ShotState {
    x : int
    y : int
    vx : int
    vy : int
    active : int
    ttl : int
}

struct ParticleState {
    x : int
    y : int
    vx : int
    vy : int
    ttl : int
    colorRGBA : uint
}

struct GameState {
    worldKey : uint64
    playerEntity : uint64
    rngState : uint64
    stateChecksum : uint64
    tick : int
    score : int
    hp : int
    stamina : int
    dashCooldown : int
    shotCooldown : int
    combo : int
    coinsCollected : int
    enemiesHit : int
    status : int
    playerX : int
    playerY : int
    playerVx : int
    playerVy : int
    playerFacing : int
    flashTimer : int
    enemies : EnemyState[6]
    coins : CoinState[5]
    shots : ShotState[4]
    particles : ParticleState[8]
}

struct RenderSpriteCmd {
    x : float
    y : float
    w : float
    h : float
    zDepth : float
    cornerRadius : float
    colorRGBA : uint
    sortingLayer : int
    zIndex : int
    blendMode : int
    entityId : uint
    reserved : uint
}

struct RenderBatch {
    batchChecksum : uint64
    count : int
    clearColorRGBA : uint
    items : RenderSpriteCmd[64]
}

def fnv_mix_u64(hash : uint64; v : uint64) : uint64 {
    var h = hash ^ v
    h = h * 1099511628211ul
    return h
}

def fnv_mix_i32(hash : uint64; v : int) : uint64 {
    return fnv_mix_u64(hash, uint64(uint(v)))
}

def next_rng(var state : GameState) : uint {
    state.rngState = state.rngState * 6364136223846793005ul + 1442695040888963407ul
    return uint((state.rngState >> 32ul) & 0xfffffffful)
}

def pack_rgba(r : uint; g : uint; b : uint; a : uint) : uint {
    return (r & 0xffu) | ((g & 0xffu) << 8u) | ((b & 0xffu) << 16u) | ((a & 0xffu) << 24u)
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

def abs_i32(v : int) : int {
    if (v < 0) {
        return -v
    }
    return v
}

def spawn_particle(var state : GameState; px : int; py : int; vx : int; vy : int; ttl : int; rgba : uint) {
    for (i in range(8)) {
        if (state.particles[i].ttl <= 0) {
            state.particles[i].x = px
            state.particles[i].y = py
            state.particles[i].vx = vx
            state.particles[i].vy = vy
            state.particles[i].ttl = ttl
            state.particles[i].colorRGBA = rgba
            return
        }
    }
}

def push_sprite(var batch : RenderBatch; x : int; y : int; w : int; h : int;
                rgba : uint; layer : int; zIndex : int; blendMode : int;
                cornerRadius : float; entityId : uint) {
    if (batch.count >= 64) {
        return
    }
    let idx = batch.count
    batch.items[idx].x = float(x)
    batch.items[idx].y = float(y)
    batch.items[idx].w = float(w)
    batch.items[idx].h = float(h)
    batch.items[idx].zDepth = 0.0
    batch.items[idx].cornerRadius = cornerRadius
    batch.items[idx].colorRGBA = rgba
    batch.items[idx].sortingLayer = layer
    batch.items[idx].zIndex = zIndex
    batch.items[idx].blendMode = blendMode
    batch.items[idx].entityId = entityId
    batch.items[idx].reserved = 0u
    batch.count += 1
}

def compute_state_checksum(var state : GameState) : uint64 {
    var h = 14695981039346656037ul
    h = fnv_mix_u64(h, state.worldKey)
    h = fnv_mix_u64(h, state.playerEntity)
    h = fnv_mix_u64(h, state.rngState)
    h = fnv_mix_i32(h, state.tick)
    h = fnv_mix_i32(h, state.score)
    h = fnv_mix_i32(h, state.hp)
    h = fnv_mix_i32(h, state.stamina)
    h = fnv_mix_i32(h, state.dashCooldown)
    h = fnv_mix_i32(h, state.shotCooldown)
    h = fnv_mix_i32(h, state.combo)
    h = fnv_mix_i32(h, state.coinsCollected)
    h = fnv_mix_i32(h, state.enemiesHit)
    h = fnv_mix_i32(h, state.status)
    h = fnv_mix_i32(h, state.playerX)
    h = fnv_mix_i32(h, state.playerY)
    h = fnv_mix_i32(h, state.playerVx)
    h = fnv_mix_i32(h, state.playerVy)
    h = fnv_mix_i32(h, state.playerFacing)
    h = fnv_mix_i32(h, state.flashTimer)
    for (i in range(6)) {
        h = fnv_mix_i32(h, state.enemies[i].x)
        h = fnv_mix_i32(h, state.enemies[i].y)
        h = fnv_mix_i32(h, state.enemies[i].vx)
        h = fnv_mix_i32(h, state.enemies[i].vy)
        h = fnv_mix_i32(h, state.enemies[i].hp)
        h = fnv_mix_i32(h, state.enemies[i].alive)
        h = fnv_mix_i32(h, state.enemies[i].kind)
        h = fnv_mix_i32(h, state.enemies[i].respawnTimer)
    }
    for (i in range(5)) {
        h = fnv_mix_i32(h, state.coins[i].x)
        h = fnv_mix_i32(h, state.coins[i].y)
        h = fnv_mix_i32(h, state.coins[i].active)
        h = fnv_mix_i32(h, state.coins[i].value)
    }
    for (i in range(4)) {
        h = fnv_mix_i32(h, state.shots[i].x)
        h = fnv_mix_i32(h, state.shots[i].y)
        h = fnv_mix_i32(h, state.shots[i].vx)
        h = fnv_mix_i32(h, state.shots[i].vy)
        h = fnv_mix_i32(h, state.shots[i].active)
        h = fnv_mix_i32(h, state.shots[i].ttl)
    }
    for (i in range(8)) {
        h = fnv_mix_i32(h, state.particles[i].x)
        h = fnv_mix_i32(h, state.particles[i].y)
        h = fnv_mix_i32(h, state.particles[i].ttl)
        h = fnv_mix_u64(h, uint64(state.particles[i].colorRGBA))
    }
    return h
}

def emit_render_batch(var state : GameState; var batch : RenderBatch) {
    batch.count = 0
    batch.clearColorRGBA = pack_rgba(18u, 24u, 38u, 255u)

    // Layer 0: Arena border & checkerboard floor tiles (4x4 grid inside [16, 240) x [32, 240))
    push_sprite(batch, 12, 28, 232, 216, pack_rgba(42u, 54u, 78u, 255u), 0, 0, 1, 0.0, 1u)
    push_sprite(batch, 16, 32, 224, 208, pack_rgba(24u, 32u, 48u, 255u), 0, 1, 1, 0.0, 2u)
    for (gy in range(4)) {
        for (gx in range(4)) {
            if (((gx + gy) & 1) == 0) {
                push_sprite(batch, 16 + gx * 56, 32 + gy * 52, 56, 52,
                            pack_rgba(30u, 40u, 60u, 255u), 0, 2, 1, 0.0, uint(10 + gy * 4 + gx))
            }
        }
    }

    // Layer 1: Active Coins (gold outer + bright core)
    for (i in range(5)) {
        if (state.coins[i].active != 0) {
            let cx = state.coins[i].x
            let cy = state.coins[i].y
            let ccol = state.coins[i].value > 15 ? pack_rgba(255u, 215u, 40u, 255u) : pack_rgba(240u, 180u, 32u, 255u)
            push_sprite(batch, cx - 6, cy - 6, 12, 12, ccol, 1, 10 + i, 1, 2.0, uint(100 + i))
            push_sprite(batch, cx - 2, cy - 2, 4, 4, pack_rgba(255u, 250u, 190u, 255u), 1, 20 + i, 1, 0.0, uint(110 + i))
        }
    }

    // Layer 2: Enemies (crimson patrollers / violet chasers)
    for (i in range(6)) {
        if (state.enemies[i].alive != 0) {
            let ex = state.enemies[i].x
            let ey = state.enemies[i].y
            let bodyCol = state.enemies[i].kind == 0 ? pack_rgba(220u, 52u, 68u, 255u) : pack_rgba(176u, 64u, 220u, 255u)
            push_sprite(batch, ex - 8, ey - 8, 16, 16, bodyCol, 2, 10 + i, 1, 0.0, uint(200 + i))
            if (state.enemies[i].hp > 1) {
                push_sprite(batch, ex - 4, ey - 4, 8, 8, pack_rgba(255u, 180u, 160u, 255u), 2, 20 + i, 1, 0.0, uint(210 + i))
            }
        }
    }

    // Layer 3: Player & facing visor + optional dash aura
    let px = state.playerX
    let py = state.playerY
    if (state.dashCooldown > 6) {
        push_sprite(batch, px - 12, py - 12, 24, 24, pack_rgba(80u, 220u, 255u, 128u), 3, 1, 0, 0.0, 300u)
    }
    let playerCol = state.flashTimer > 0 ? pack_rgba(255u, 110u, 90u, 255u) : pack_rgba(48u, 208u, 140u, 255u)
    push_sprite(batch, px - 8, py - 8, 16, 16, playerCol, 3, 5, 1, 0.0, 301u)
    var vxOff = 2
    var vyOff = -2
    if (state.playerFacing == 1) {
        vxOff = -6
        vyOff = -2
    } elif (state.playerFacing == 2) {
        vxOff = -2
        vyOff = -6
    } elif (state.playerFacing == 3) {
        vxOff = -2
        vyOff = 2
    }
    push_sprite(batch, px + vxOff, py + vyOff, 4, 4, pack_rgba(235u, 255u, 248u, 255u), 3, 8, 1, 0.0, 302u)

    // Layer 4: Shots & semi-transparent hit particles
    for (i in range(4)) {
        if (state.shots[i].active != 0) {
            push_sprite(batch, state.shots[i].x - 3, state.shots[i].y - 3, 6, 6,
                        pack_rgba(96u, 245u, 255u, 255u), 4, 10 + i, 1, 0.0, uint(400 + i))
        }
    }
    for (i in range(8)) {
        if (state.particles[i].ttl > 0) {
            push_sprite(batch, state.particles[i].x - 4, state.particles[i].y - 4, 8, 8,
                        state.particles[i].colorRGBA, 4, 20 + i, 0, 0.0, uint(420 + i))
        }
    }

    // Layer 5: Top HUD Bar (HP bar, Stamina bar, Score progress bar)
    push_sprite(batch, 0, 0, 256, 24, pack_rgba(12u, 16u, 26u, 255u), 5, 0, 1, 0.0, 500u)
    // HP hearts (up to 5)
    for (h in range(5)) {
        let hcol = h < state.hp ? pack_rgba(240u, 72u, 88u, 255u) : pack_rgba(56u, 42u, 52u, 255u)
        push_sprite(batch, 12 + h * 14, 6, 10, 12, hcol, 5, 2 + h, 1, 0.0, uint(510 + h))
    }
    // Stamina gauge
    let stamW = clamp_i32((state.stamina * 64) / 100, 0, 64)
    push_sprite(batch, 92, 8, 64, 8, pack_rgba(32u, 48u, 64u, 255u), 5, 10, 1, 0.0, 520u)
    if (stamW > 0) {
        push_sprite(batch, 92, 8, stamW, 8, pack_rgba(64u, 196u, 255u, 255u), 5, 11, 1, 0.0, 521u)
    }
    // Score gauge
    let scoreW = clamp_i32(state.score / 2, 0, 80)
    push_sprite(batch, 168, 8, 80, 8, pack_rgba(40u, 38u, 28u, 255u), 5, 12, 1, 0.0, 522u)
    if (scoreW > 0) {
        push_sprite(batch, 168, 8, scoreW, 8, pack_rgba(250u, 204u, 48u, 255u), 5, 13, 1, 0.0, 523u)
    }

    var bh = 14695981039346656037ul
    bh = fnv_mix_i32(bh, batch.count)
    bh = fnv_mix_u64(bh, uint64(batch.clearColorRGBA))
    for (i in range(batch.count)) {
        bh = fnv_mix_i32(bh, int(batch.items[i].x))
        bh = fnv_mix_i32(bh, int(batch.items[i].y))
        bh = fnv_mix_i32(bh, int(batch.items[i].w))
        bh = fnv_mix_i32(bh, int(batch.items[i].h))
        bh = fnv_mix_u64(bh, uint64(batch.items[i].colorRGBA))
        bh = fnv_mix_i32(bh, batch.items[i].sortingLayer)
        bh = fnv_mix_i32(bh, batch.items[i].zIndex)
        bh = fnv_mix_i32(bh, batch.items[i].blendMode)
        bh = fnv_mix_u64(bh, uint64(batch.items[i].entityId))
    }
    batch.batchChecksum = bh
}

[export]
def init_game(var state : GameState; seed : uint64; worldKey : uint64; playerEntity : uint64) : int {
    if (worldKey == 0ul || playerEntity == 0ul) {
        return -40
    }
    state.worldKey = worldKey
    state.playerEntity = playerEntity
    state.rngState = seed ^ 0x9e3779b97f4a7c15ul
    state.tick = 0
    state.score = 0
    state.hp = 5
    state.stamina = 100
    state.dashCooldown = 0
    state.shotCooldown = 0
    state.combo = 1
    state.coinsCollected = 0
    state.enemiesHit = 0
    state.status = 0
    state.playerX = 64
    state.playerY = 136
    state.playerVx = 0
    state.playerVy = 0
    state.playerFacing = 0
    state.flashTimer = 0

    for (i in range(6)) {
        state.enemies[i].x = 128 + (i % 3) * 36
        state.enemies[i].y = 60 + (i / 3) * 112
        state.enemies[i].vx = (i % 2 == 0) ? 2 : -2
        state.enemies[i].vy = (i < 3) ? 1 : -1
        state.enemies[i].hp = (i % 2 == 0) ? 2 : 1
        state.enemies[i].alive = 1
        state.enemies[i].kind = i % 2
        state.enemies[i].respawnTimer = 0
    }
    for (i in range(5)) {
        state.coins[i].x = 44 + i * 42
        state.coins[i].y = 56 + ((i * 53) % 152)
        state.coins[i].active = 1
        state.coins[i].value = (i % 2 == 0) ? 10 : 20
    }
    for (i in range(4)) {
        state.shots[i].x = 0
        state.shots[i].y = 0
        state.shots[i].vx = 0
        state.shots[i].vy = 0
        state.shots[i].active = 0
        state.shots[i].ttl = 0
    }
    for (i in range(8)) {
        state.particles[i].x = 0
        state.particles[i].y = 0
        state.particles[i].vx = 0
        state.particles[i].vy = 0
        state.particles[i].ttl = 0
        state.particles[i].colorRGBA = 0u
    }
    state.stateChecksum = compute_state_checksum(state)
    return 0
}

[export]
def step_game(var state : GameState; tick : int; moveX : int; moveY : int; action : int; var batch : RenderBatch) : int {
    if (state.worldKey == 0ul || state.playerEntity == 0ul) {
        return -40
    }
    if (tick != state.tick + 1) {
        return -2
    }
    state.tick = tick

    if (state.dashCooldown > 0) {
        state.dashCooldown -= 1
    }
    if (state.shotCooldown > 0) {
        state.shotCooldown -= 1
    }
    if (state.flashTimer > 0) {
        state.flashTimer -= 1
    }
    if (state.stamina < 100) {
        state.stamina = clamp_i32(state.stamina + 2, 0, 100)
    }

    if (state.status == 0) {
        let mx = clamp_i32(moveX, -1, 1)
        let my = clamp_i32(moveY, -1, 1)
        if (mx > 0) {
            state.playerFacing = 0
        } elif (mx < 0) {
            state.playerFacing = 1
        } elif (my < 0) {
            state.playerFacing = 2
        } elif (my > 0) {
            state.playerFacing = 3
        }

        var speed = 4
        if ((action & 2) != 0 && state.dashCooldown == 0 && state.stamina >= 30) {
            speed = 10
            state.stamina -= 30
            state.dashCooldown = 10
            spawn_particle(state, state.playerX, state.playerY, -mx * 2, -my * 2, 8, pack_rgba(96u, 224u, 255u, 160u))
        }
        state.playerVx = mx * speed
        state.playerVy = my * speed
        state.playerX = clamp_i32(state.playerX + state.playerVx, 24, 232)
        state.playerY = clamp_i32(state.playerY + state.playerVy, 40, 232)

        // Action bit 0: fire shot along facing direction
        if ((action & 1) != 0 && state.shotCooldown == 0) {
            for (s in range(4)) {
                if (state.shots[s].active == 0) {
                    state.shots[s].active = 1
                    state.shots[s].x = state.playerX
                    state.shots[s].y = state.playerY
                    state.shots[s].vx = state.playerFacing == 0 ? 8 : (state.playerFacing == 1 ? -8 : 0)
                    state.shots[s].vy = state.playerFacing == 2 ? -8 : (state.playerFacing == 3 ? 8 : 0)
                    state.shots[s].ttl = 26
                    state.shotCooldown = 5
                    break
                }
            }
        }

        // Update shots & check shot-enemy hits
        for (s in range(4)) {
            if (state.shots[s].active != 0) {
                state.shots[s].x += state.shots[s].vx
                state.shots[s].y += state.shots[s].vy
                state.shots[s].ttl -= 1
                if (state.shots[s].ttl <= 0 || state.shots[s].x < 18 || state.shots[s].x > 238 ||
                    state.shots[s].y < 34 || state.shots[s].y > 238) {
                    state.shots[s].active = 0
                } else {
                    for (e in range(6)) {
                        if (state.enemies[e].alive != 0 &&
                            abs_i32(state.shots[s].x - state.enemies[e].x) <= 12 &&
                            abs_i32(state.shots[s].y - state.enemies[e].y) <= 12) {
                            state.shots[s].active = 0
                            state.enemies[e].hp -= 1
                            state.enemiesHit += 1
                            state.score += 15 * state.combo
                            spawn_particle(state, state.enemies[e].x, state.enemies[e].y, 1, -2, 10, pack_rgba(255u, 140u, 64u, 192u))
                            if (state.enemies[e].hp <= 0) {
                                state.enemies[e].alive = 0
                                state.enemies[e].respawnTimer = 24
                                state.combo = clamp_i32(state.combo + 1, 1, 4)
                                state.score += 25
                            }
                            break
                        }
                    }
                }
            }
        }

        // Update enemies (patrol bounce + gentle chase for kind 1)
        for (e in range(6)) {
            if (state.enemies[e].alive == 0) {
                if (state.enemies[e].respawnTimer > 0) {
                    state.enemies[e].respawnTimer -= 1
                    if (state.enemies[e].respawnTimer == 0) {
                        let r = next_rng(state)
                        state.enemies[e].x = 40 + int(r % 176u)
                        state.enemies[e].y = 52 + int((r >> 8u) % 164u)
                        state.enemies[e].hp = (e % 2 == 0) ? 2 : 1
                        state.enemies[e].alive = 1
                    }
                }
            } else {
                if (state.enemies[e].kind == 1 && (tick & 3) == 0) {
                    state.enemies[e].vx = state.playerX > state.enemies[e].x ? 2 : -2
                    state.enemies[e].vy = state.playerY > state.enemies[e].y ? 1 : -1
                }
                state.enemies[e].x += state.enemies[e].vx
                state.enemies[e].y += state.enemies[e].vy
                if (state.enemies[e].x <= 24 || state.enemies[e].x >= 232) {
                    state.enemies[e].vx = -state.enemies[e].vx
                    state.enemies[e].x = clamp_i32(state.enemies[e].x, 24, 232)
                }
                if (state.enemies[e].y <= 40 || state.enemies[e].y >= 232) {
                    state.enemies[e].vy = -state.enemies[e].vy
                    state.enemies[e].y = clamp_i32(state.enemies[e].y, 40, 232)
                }
                if (state.flashTimer == 0 &&
                    abs_i32(state.playerX - state.enemies[e].x) <= 14 &&
                    abs_i32(state.playerY - state.enemies[e].y) <= 14) {
                    state.hp = clamp_i32(state.hp - 1, 0, 5)
                    state.combo = 1
                    state.flashTimer = 10
                    spawn_particle(state, state.playerX, state.playerY, -2, -2, 10, pack_rgba(255u, 64u, 96u, 192u))
                    if (state.hp == 0) {
                        state.status = 2
                    }
                }
            }
        }

        // Coin pickup + deterministic RNG respawn
        for (c in range(5)) {
            if (state.coins[c].active != 0 &&
                abs_i32(state.playerX - state.coins[c].x) <= 14 &&
                abs_i32(state.playerY - state.coins[c].y) <= 14) {
                state.score += state.coins[c].value * state.combo
                state.coinsCollected += 1
                spawn_particle(state, state.coins[c].x, state.coins[c].y, 0, -2, 8, pack_rgba(255u, 230u, 80u, 192u))
                let r = next_rng(state)
                state.coins[c].x = 32 + int(r % 192u)
                state.coins[c].y = 48 + int((r >> 8u) % 172u)
            }
        }

        if (state.score >= 300 && state.status == 0) {
            state.status = 1
        }
    }

    // Update particles
    for (p in range(8)) {
        if (state.particles[p].ttl > 0) {
            state.particles[p].x += state.particles[p].vx
            state.particles[p].y += state.particles[p].vy
            state.particles[p].ttl -= 1
        }
    }

    state.stateChecksum = compute_state_checksum(state)
    emit_render_batch(state, batch)
    return 0
}

[export]
def trigger_panic(var state : GameState) : int {
    panic("nova_e02_aot_injected_panic")
    return state.score
}
