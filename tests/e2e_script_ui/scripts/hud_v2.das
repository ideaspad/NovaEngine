options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    // Reorder declarations and add 64-bit field sharing low 32 bits with score (7).
    define_int(layout, 4294967303ul, 5l)
    define_int(layout, 23ul, 2l)
    define_bool(layout, 19ul, true)
    define_int(layout, 11ul, 100l)
    define_int(layout, 7ul, 0l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    if (delta < 0) {
        // Mutate draft before panicking to prove ReloadSession discards dirty draft.
        write_int(draft, 7ul, read_int(draft, 7ul) + 999l)
        panic("discard ui click draft")
    }
    let bonus = read_int(draft, 4294967303ul)
    if (bonus != 5l) {
        panic("bonus default missing")
    }
    let step = int64(delta)
    let score = read_int(draft, 7ul) + 20l * step + bonus
    let combo = read_int(draft, 23ul) + 1l
    var hp = read_int(draft, 11ul) - 25l * step
    if (hp < 0l) {
        hp = 0l
    }
    write_int(draft, 7ul, score)
    write_int(draft, 23ul, combo)
    write_int(draft, 11ul, hp)
    write_bool(draft, 19ul, hp > 0l)
    return int(score)
}
