// cycle=000
options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
    define_bool(layout, 13ul, true)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let score = read_int(draft, 7ul)
    let shield = read_bool(draft, 13ul)
    if (delta < 0) {
        write_int(draft, 7ul, score + 9999l)
        write_bool(draft, 13ul, !shield)
        panic("v1 rollback panic")
    }
    let nextScore = score + int64(delta) * 10l
    write_int(draft, 7ul, nextScore)
    if (delta > 1) {
        write_bool(draft, 13ul, !shield)
    }
    return int(nextScore)
}
