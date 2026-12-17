options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let score = read_int(draft, 7ul) + 10l
    write_int(draft, 7ul, score)
    return int(score)
}
