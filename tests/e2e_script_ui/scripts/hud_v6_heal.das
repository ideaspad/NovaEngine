options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_bool(layout, 29ul, true)
    define_int(layout, 7ul, 0l)
    define_int(layout, 11ul, 100l)
    define_bool(layout, 19ul, true)
    define_int(layout, 4294967303ul, 5l)
    define_int(layout, 23ul, 2l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let step = int64(delta)
    let score = read_int(draft, 7ul) + 30l * step
    var hp = read_int(draft, 11ul) + 25l * step
    if (hp > 100l) {
        hp = 100l
    }
    let combo = read_int(draft, 23ul) + 1l
    write_int(draft, 7ul, score)
    write_int(draft, 11ul, hp)
    write_bool(draft, 19ul, hp > 0l)
    write_int(draft, 23ul, combo)
    write_bool(draft, 29ul, true)
    return int(score)
}
