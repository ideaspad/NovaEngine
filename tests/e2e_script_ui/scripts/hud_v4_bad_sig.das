options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
    define_int(layout, 11ul, 100l)
    define_bool(layout, 19ul, true)
}

[export]
def click(delta : int) : int {
    return delta
}
