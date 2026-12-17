// cycle=000
options gen2
require nova_reload

[export]
def describe(var layout : ReloadLayout) {
    define_int(layout, 4294967303ul, 5l)
    define_int(layout, 7ul, 0l)
    define_bool(layout, 13ul, true)
}

[export]
def click(delta : int) : int {
    return delta
}
