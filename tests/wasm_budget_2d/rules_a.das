options gen2
options stack = 65536

// Tier A Standalone Nano AOT gameplay script (Rule A: +10 score delta).
// Compiled offline by real daScript 0.6.6 utils/aot/main.das into rules_a.das.{h,cpp}
// and linked with libnova_das_nano.a (zero compiler frontend, -fno-exceptions).

struct WorldEntity {
    x : int
    y : int
    vx : int
    vy : int
    kind : int
    active : int
    radius : int
    value : int
}

struct WorldState {
    worldKey : uint64
    rngState : uint64
    stateChecksum : uint64
    levelId : uint
    tick : uint
    score : int
    scoreDelta : int
    playerX : int
    playerY : int
    playerVx : int
    playerVy : int
    boostClicks : uint
    actionCount : uint
    lastBoostTick : int
    ruleId : uint
    activeObjects : uint
    coinsCollected : uint
    gameOver : uint
    eventCount : uint
    entities : WorldEntity[8]
}

def fnv_mix_u64(hash : uint64; v : uint64) : uint64 {
    return (hash ^ v) * 1099511628211ul
}

def fnv_mix_i32(hash : uint64; v : int) : uint64 {
    return fnv_mix_u64(hash, uint64(uint(v)))
}

def fnv_mix_u32(hash : uint64; v : uint) : uint64 {
    return fnv_mix_u64(hash, uint64(v))
}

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

def compute_checksum(st : WorldState) : uint64 {
    var h = 14695981039346656037ul
    h = fnv_mix_u64(h, st.worldKey)
    h = fnv_mix_u64(h, st.rngState)
    h = fnv_mix_u32(h, st.levelId)
    h = fnv_mix_u32(h, st.tick)
    h = fnv_mix_i32(h, st.score)
    h = fnv_mix_i32(h, st.scoreDelta)
    h = fnv_mix_i32(h, st.playerX)
    h = fnv_mix_i32(h, st.playerY)
    h = fnv_mix_i32(h, st.playerVx)
    h = fnv_mix_i32(h, st.playerVy)
    h = fnv_mix_u32(h, st.boostClicks)
    h = fnv_mix_u32(h, st.actionCount)
    h = fnv_mix_i32(h, st.lastBoostTick)
    h = fnv_mix_u32(h, st.ruleId)
    h = fnv_mix_u32(h, st.activeObjects)
    h = fnv_mix_u32(h, st.coinsCollected)
    h = fnv_mix_u32(h, st.gameOver)
    h = fnv_mix_u32(h, st.eventCount)
    for (i in range(8)) {
        h = fnv_mix_i32(h, st.entities[i].x)
        h = fnv_mix_i32(h, st.entities[i].y)
        h = fnv_mix_i32(h, st.entities[i].vx)
        h = fnv_mix_i32(h, st.entities[i].vy)
        h = fnv_mix_i32(h, st.entities[i].kind)
        h = fnv_mix_i32(h, st.entities[i].active)
        h = fnv_mix_i32(h, st.entities[i].radius)
        h = fnv_mix_i32(h, st.entities[i].value)
    }
    return h
}

[export]
def init_world(var st : WorldState; seed : uint64; worldKey : uint64; levelId : uint) : int {
    st.worldKey = worldKey
    st.rngState = seed
    st.levelId = levelId
    st.tick = 0u
    st.score = 0
    st.scoreDelta = 10
    st.playerX = 80
    st.playerY = 100
    st.playerVx = 0
    st.playerVy = 0
    st.boostClicks = 0u
    st.actionCount = 0u
    st.lastBoostTick = -1
    st.ruleId = 1u
    st.coinsCollected = 0u
    st.gameOver = 0u
    st.eventCount = 0u

    // 4 Coins (indices 0..3) and 4 Hazards (indices 4..7)
    for (i in range(4)) {
        let rx = int(next_rng(st) % 240u) + 40
        let ry = int(next_rng(st) % 140u) + 30
        st.entities[i].x = i == 0 ? 112 : rx
        st.entities[i].y = i == 0 ? 100 : ry
        st.entities[i].vx = (i % 2 == 0) ? 1 : -1
        st.entities[i].vy = 0
        st.entities[i].kind = 1
        st.entities[i].active = 1
        st.entities[i].radius = 12
        st.entities[i].value = 10
    }
    for (i in range(4)) {
        let idx = i + 4
        let hx = int(next_rng(st) % 220u) + 60
        let hy = int(next_rng(st) % 140u) + 30
        st.entities[idx].x = hx
        st.entities[idx].y = hy
        st.entities[idx].vx = (i % 2 == 0) ? -3 : 3
        st.entities[idx].vy = (i < 2) ? 2 : -2
        st.entities[idx].kind = 2
        st.entities[idx].active = 1
        st.entities[idx].radius = 10
        st.entities[idx].value = 0
    }
    st.activeObjects = 8u
    st.stateChecksum = compute_checksum(st)
    return 0
}

[export]
def step_world(var st : WorldState; moveDir : int; moveY : int; actionPressed : int; boostClicked : int) : int {
    st.tick += 1u
    st.ruleId = 1u
    st.scoreDelta = 10

    let dx = clamp_i32(moveDir, -1, 1) * 8
    let dy = clamp_i32(moveY, -1, 1) * 6
    st.playerVx = dx
    st.playerVy = dy
    st.playerX = clamp_i32(st.playerX + dx, 16, 304)
    st.playerY = clamp_i32(st.playerY + dy, 16, 184)

    if (actionPressed != 0 && st.gameOver == 0u) {
        st.actionCount += 1u
        st.score += 10
        st.eventCount += 1u
    }

    let curTick = int(st.tick)
    if (boostClicked != 0 && st.lastBoostTick != curTick && st.gameOver == 0u) {
        st.lastBoostTick = curTick
        st.boostClicks += 1u
        st.score += 10
        st.eventCount += 1u
    }

    var liveCount = 0u
    for (i in range(8)) {
        if (st.entities[i].active == 0) {
            continue
        }
        var nx = st.entities[i].x + st.entities[i].vx
        var ny = st.entities[i].y + st.entities[i].vy
        if (nx < 16 || nx > 304) {
            st.entities[i].vx = -st.entities[i].vx
            nx = clamp_i32(nx, 16, 304)
        }
        if (ny < 16 || ny > 184) {
            st.entities[i].vy = -st.entities[i].vy
            ny = clamp_i32(ny, 16, 184)
        }
        st.entities[i].x = nx
        st.entities[i].y = ny

        if (st.entities[i].kind == 1) {
            let ex = nx - st.playerX
            let ey = ny - st.playerY
            let ax = ex < 0 ? -ex : ex
            let ay = ey < 0 ? -ey : ey
            if (ax <= 18 && ay <= 18) {
                st.coinsCollected += 1u
                st.score += 10
                st.eventCount += 1u
                // Respawn coin deterministically
                st.entities[i].x = int(next_rng(st) % 240u) + 40
                st.entities[i].y = int(next_rng(st) % 140u) + 30
            }
        }
        liveCount += 1u
    }

    st.activeObjects = liveCount
    st.stateChecksum = compute_checksum(st)
    return 0
}

[export]
def trigger_panic(var st : WorldState) : int {
    panic("nova_budget_aot_injected_panic")
    return st.score
}
