options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 7ul, 0l)
}

[export]
def click(delta : int) : int {
    return delta
}
