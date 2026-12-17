// cycle=000
options gen2
require nova_reload

var forbidden_global : int = 0

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
}

[export]
def click(var draft : ReloadState; delta : int) : int {
    forbidden_global += delta
    return forbidden_global
}
