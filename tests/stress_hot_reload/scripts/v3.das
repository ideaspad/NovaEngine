// cycle=000
options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    // Low 32 bits match score (7ul). Drop bonus and shield, add combo and turbo.
    define_int(layout, 8589934599ul, 3l)
    define_bool(layout, 29ul, false)
    define_int(layout, 7ul, 0l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let score = read_int(draft, 7ul)
    let combo = read_int(draft, 8589934599ul)
    let turbo = read_bool(draft, 29ul)
    if (combo < 3l) {
        panic("v3 combo missing")
    }
    if (delta < 0) {
        write_int(draft, 7ul, score + 5555l)
        write_int(draft, 8589934599ul, 999l)
        write_bool(draft, 29ul, !turbo)
        panic("v3 rollback panic")
    }
    let nextScore = score + int64(delta) * 30l + combo
    write_int(draft, 7ul, nextScore)
    write_int(draft, 8589934599ul, combo + 2l)
    write_bool(draft, 29ul, !turbo)
    return int(nextScore)
}
