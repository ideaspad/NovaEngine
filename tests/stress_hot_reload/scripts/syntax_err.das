// cycle=000
options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    let broken = read_int(draft, 7ul) +
    return int(broken)
}
