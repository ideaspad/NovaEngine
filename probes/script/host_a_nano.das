options gen2
options stack = 65536

struct HostState {
    tick : int
    score : int
    x : int
    y : int
    actionSeq : int
    events : int
    worldKey : uint64
    entityHandle : uint64
    lastError : int
    reserved : int
}

struct ScoreEventRecord {
    worldKey : uint64
    entityHandle : uint64
    tick : int
    score : int
    x : int
    reserved : int
}

struct StepEventBatch {
    count : int
    reserved : int
    items : ScoreEventRecord[32]
}

[export]
def step_host_a(var state : HostState; tick : int; clicks : int; var batch : StepEventBatch) : int {
    if (state.worldKey == 0ul || state.entityHandle == 0ul) {
        state.lastError = -40
        return -40
    }
    state.tick = tick
    state.events = 0
    batch.count = 0
    for (i in range(clicks)) {
        state.actionSeq += 1
        state.score += 10
        state.x += 16
        state.events += 1
        if (batch.count < 32) {
            batch.items[batch.count].worldKey = state.worldKey
            batch.items[batch.count].entityHandle = state.entityHandle
            batch.items[batch.count].tick = state.tick
            batch.items[batch.count].score = state.score
            batch.items[batch.count].x = state.x
            batch.items[batch.count].reserved = 0
            batch.count += 1
        }
    }
    state.lastError = 0
    return 0
}

[export]
def trigger_panic(var state : HostState) : int {
    panic("nova_injected_nano_panic")
    return state.score
}
