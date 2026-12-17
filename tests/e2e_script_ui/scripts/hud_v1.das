options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
    define_int(layout, 11ul, 100l)
    define_bool(layout, 19ul, true)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let step = int64(delta)
    let score = read_int(draft, 7ul) + 10l * step
    var hp = read_int(draft, 11ul) - 15l * step
    if (hp < 0l) {
        hp = 0l
    }
    write_int(draft, 7ul, score)
    write_int(draft, 11ul, hp)
    write_bool(draft, 19ul, hp > 0l)
    return int(score)
}
