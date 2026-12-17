// cycle=000
options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    // Low 32 bits match score (7ul). Declare bonus first to reorder layout.
    define_int(layout, 4294967303ul, 5l)
    define_int(layout, 7ul, 0l)
    define_bool(layout, 13ul, true)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let score = read_int(draft, 7ul)
    let bonus = read_int(draft, 4294967303ul)
    let shield = read_bool(draft, 13ul)
    if (bonus < 5l) {
        panic("v2 bonus missing")
    }
    if (delta < 0) {
        write_int(draft, 7ul, score + 8888l)
        write_int(draft, 4294967303ul, 777l)
        write_bool(draft, 13ul, !shield)
        panic("v2 rollback panic")
    }
    let nextScore = score + int64(delta) * 20l + bonus
    write_int(draft, 7ul, nextScore)
    write_int(draft, 4294967303ul, bonus + 1l)
    return int(nextScore)
}
