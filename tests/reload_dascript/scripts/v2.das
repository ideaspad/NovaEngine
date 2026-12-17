options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    // Same low 32 bits as score. Declare bonus first to change both offsets.
    define_int(layout, 4294967303ul, 5l)
    define_int(layout, 7ul, 0l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let score = read_int(draft, 7ul) + 20l
    write_int(draft, 7ul, score)
    if (delta < 0) {
        panic("discard this draft")
    }
    if (read_int(draft, 4294967303ul) != 5l) {
        panic("bonus default missing")
    }
    return int(score)
}
